-- SPDX-License-Identifier: MIT
--
-- The call sound of a Bluetooth headset goes over the wires between the sound card's
-- mixer and the Bluetooth chip (bluez5.hw-offload-sco). WirePlumber passes the sound
-- of the headset's "Handsfree" on to the sound card. This does the rest:
--  - the card uses its "Bluetooth" profile while the headset is in its call mode
--  - calls start on the headset, and so does recording if the headset plays the sound;
--    the headset goes back to music afterwards
--  - the card stays in its call profile for as long as a call lasts

cutils = require ("common-utils")
devinfo = require ("device-info-cache")
log = Log.open_topic ("s-device")

CARD = "alsa_card.platform-sound"
CARD_SINK = "alsa_output.platform-sound."
CARD_SOURCE = "alsa_input.platform-sound."
PICKED = "default.configured.audio.sink"

in_call = false
settled = false		-- the card has been in a call profile in this call
recording = false	-- the headset is in call mode for a program that records
borrowed = false	-- the headset goes back to music after the call or the recording
before_call = nil	-- the user's pick, the card's profile, and if headphones were plugged in
wired = nil		-- headphones are plugged in
asked = nil		-- "on" while the headset is on its way to the call mode, "back" if not wanted any more
music = nil		-- the headset's profile before the call mode
linked = nil		-- the headset with an open link
correction = nil	-- the card's profile to replace, and what with
pick_pending = false	-- the card's output is to become the picked one when it appears
own_picks = {}		-- picks written here, not by the user, that are still to be notified
last_pick = nil		-- the last one of them
was = {}		-- the last known profile of the card and of the headset
muted = { card = {}, headset = {} }

devices = ObjectManager { Interest { type = "device" } }
nodes = ObjectManager {
  Interest { type = "node", Constraint { "node.name", "matches", "*.bluez_*put.*" } },
  Interest { type = "node", Constraint { "node.name", "matches", "alsa_*put.platform-sound.*__Bluetooth__*" } },
}
sinks = ObjectManager {
  Interest {
    type = "node",
    Constraint { "node.name", "matches", "*put.*" },
    Constraint { "media.class", "=", "Audio/Sink" },
  }
}
sources = ObjectManager {
  Interest {
    type = "node",
    Constraint { "node.name", "matches", "alsa_input.platform-sound.*" },
    Constraint { "media.class", "=", "Audio/Source" },
  }
}
-- a program that asks for a certain microphone gets that one
streams = ObjectManager {
  Interest {
    type = "node",
    Constraint { "media.class", "=", "Stream/Input/Audio" },
    Constraint { "node.link-group", "-", type = "pw" },
    Constraint { "target.object", "-", type = "pw" },
    Constraint { "stream.monitor", "!", "true", type = "pw" },
    Constraint { "stream.capture.sink", "!", "true", type = "pw" },
  }
}
metadata = cutils.get_default_metadata_object ()

function current (device)
  for p in device:iterate_params ("Profile") do
    return cutils.parseParam (p, "Profile")
  end
end

function is_call (name)
  return name:find ("Voice Call", 1, true) == 1
end

function on_headset (name)
  return name:find ("Bluetooth", 1, true) ~= nil
end

function has_headphones (name)
  return name:find ("Headphones", 1, true) ~= nil
end

function is_call_mode (name)
  return name:find ("headset-head-unit", 1, true) == 1
end

function is_music (name)
  return name ~= "off" and not is_call_mode (name)
end

function named (name)
  return function (n) return n == name end
end

function without_headset (verb)
  return function (n) return n:find (verb, 1, true) == 1 and not on_headset (n) end
end

function best (device, test)
  local found = nil
  for p in device:iterate_params ("EnumProfile") do
    local profile = cutils.parseParam (p, "EnumProfile")
    if profile and test (profile.name) and
        (profile.available ~= "no" or on_headset (profile.name)) and
        (not found or found.priority < profile.priority) then
      found = profile
    end
  end
  return found
end

-- The profile with the same output, and a microphone that is there
function same_output (device, name, verb)
  local output = name:match ("Speaker") or name:match ("Headphones") or name:match ("Bluetooth")
  return output and best (device, function (n)
    return n:find (verb, 1, true) == 1 and n:find (output, 1, true) ~= nil
  end) or best (device, without_headset (verb))
end

function card ()
  return devices:lookup { Constraint { "device.name", "=", CARD } }
end

function card_profile ()
  local c = card ()
  return c, c and current (c)
end

function in_call_mode (device)
  local profile = device and current (device)
  return profile ~= nil and is_call_mode (profile.name)
end

-- Of several, the one in its call mode, then the one that plays
function headset ()
  local sink = metadata and metadata:find (0, "default.audio.sink") or ""
  local found, playing = nil, false
  for d in devices:iterate { Constraint { "device.api", "=", "bluez5" } } do
    if in_call_mode (d) then
      return d
    elseif not playing and best (d, is_call_mode) then
      local address = (d.properties["device.name"] or ""):gsub ("^bluez_card%.", "")
      playing = address ~= "" and sink:find (address, 1, true) ~= nil
      if playing or not found then
        found = d
      end
    end
  end
  return found
end

function verb ()
  return in_call and "Voice Call" or "HiFi"
end

function set_profile (device, profile)
  if profile then
    log:info (device, "profile " .. profile.name)
    device:set_param ("Profile", Pod.Object {
      "Spa:Pod:Object:Param:Profile", "Profile",
      index = profile.index,
    })
  end
end

function set_picked (value)
  if not metadata or not value then
    return
  end
  -- the same value again is not notified
  local latest = next (own_picks) and last_pick or metadata:find (0, PICKED)
  if value ~= latest then
    own_picks[value] = (own_picks[value] or 0) + 1
    last_pick = value
    metadata:set (0, PICKED, "Spa:String:JSON", value)
  end
end

-- What the name of the card's output in a profile starts with
function sink_of (profile_name)
  return CARD_SINK .. (is_call (profile_name) and "Voice_Call__" or "HiFi__") ..
      (profile_name:match ("Speaker") or profile_name:match ("Headphones") or "")
end

-- An earlier node of that name can still be there, or be left behind
function newest (manager, prefix)
  local found, highest = nil, -1
  for node in manager:iterate { Constraint { "node.name", "matches", prefix .. "*" } } do
    local serial = tonumber (node.properties["object.serial"]) or 0
    if serial > highest then
      found, highest = node, serial
    end
  end
  return found
end

-- Desktops wait for the output they have picked, which is not the one that comes when
-- its profile is corrected, or when a call starts. Called again when an output appears
function pick_current ()
  local _, profile = card_profile ()
  if not pick_pending or not profile then
    return
  end
  local node = newest (sinks, on_headset (profile.name) and "input.bluez_output." or sink_of (profile.name))
  if node then
    pick_pending = false
    set_picked (Json.Object { name = node.properties["node.name"] }:to_string ())
  end
end

function set_link (device, on)
  device:set_param ("Props", Pod.Object {
    "Spa:Pod:Object:Param:Props", "Props",
    bluetoothOffloadActive = on,
  })
end

function set_call_mode (on)
  local device = headset ()
  if not device or in_call_mode (device) == on then
    return
  end
  if on then
    local profile = current (device)
    music = profile and is_music (profile.name) and profile.name or music
    borrowed, asked = true, "on"
    set_profile (device, best (device, is_call_mode))
  else
    set_link (device, false)
    linked, borrowed = nil, borrowed and in_call
    set_profile (device, music and best (device, named (music)) or best (device, is_music))
  end
end

function use_call_mode ()
  local c, profile = card_profile ()
  if not in_call_mode (headset ()) then
    set_call_mode (true)
    borrowed = in_call
  elseif profile and not on_headset (profile.name) then
    set_profile (c, best (c, named (verb () .. " (Bluetooth)")))
  end
end

function routes (device)
  local found = {}
  for p in device:iterate_params ("Route") do
    local route = cutils.parseParam (p, "Route")
    if route and route.props then
      route.props = route.props.properties
      found[route.direction] = route
    end
  end
  return found
end

function set_route (device, route, mute)
  device:set_param ("Route", Pod.Object {
    "Spa:Pod:Object:Param:Route", "Route",
    index = route.index,
    device = route.device,
    props = Pod.Object { "Spa:Pod:Object:Param:Props", "Route", mute = mute },
  })
end

-- The volume is the headset's own. Its mute is done by the card, and either can be
-- pressed: the headset's in the sound menu, the card's by the Calls app
function follow_mute (side)
  local ends = { card = card (), headset = headset () }
  local other = side == "card" and "headset" or "card"
  if not linked or not ends.card or not ends.headset then
    return
  end
  local theirs = routes (ends[other])
  for direction, route in pairs (routes (ends[side])) do
    local mute = route.props.mute
    if mute ~= muted[side][direction] then
      muted[side][direction] = mute
      if theirs[direction] and mute ~= muted[other][direction] then
        set_route (ends[other], theirs[direction], mute)
      end
    end
  end
end

function open_link ()
  local device = headset ()
  local c, profile = card_profile ()
  if not profile or not on_headset (profile.name) or not in_call_mode (device) or
      linked == device["bound-id"] then
    return
  end
  log:info (device, "opening the voice link")
  linked = device["bound-id"]
  set_link (device, true)
  muted = { card = {}, headset = {} }
  for direction, route in pairs (routes (device)) do
    local mute = route.props.mute == true
    muted.headset[direction], muted.card[direction] = mute, mute
  end
  for direction, route in pairs (routes (c)) do
    if muted.card[direction] ~= nil and route.props.mute ~= muted.card[direction] then
      set_route (c, route, muted.card[direction])
    end
  end
end

function connect_nodes ()
  for stream in nodes:iterate { Constraint { "media.class", "matches", "Stream/*" } } do
    local target = newest (nodes, stream.properties["media.class"] == "Stream/Output/Audio" and CARD_SINK or CARD_SOURCE)
    if metadata and target then
      metadata:set (stream["bound-id"], "target.object", "Spa:Id", target.properties["object.serial"])
    end
  end
end

-- A profile that is replaced before its nodes are there leaves dead ones behind
function correct_card ()
  local c, profile = card_profile ()
  if not correction or not profile then
    return
  end
  local to = profile.name == correction.from and correction.to
  if not to or newest (sinks, sink_of (profile.name)) and
      newest (sources, CARD_SOURCE .. (is_call (profile.name) and "Voice_Call__" or "HiFi__")) then
    correction = nil
    set_profile (c, to)
  end
end

function card_changed ()
  local c, profile = card_profile ()
  if not profile or profile.name == was.card then
    return
  end
  local name, before = profile.name, was.card
  local calls = is_call (name)

  -- desktops pick a profile by its output alone
  if in_call and settled and not calls or profile.available == "no" and not on_headset (name) then
    local other = same_output (c, name, (calls or in_call and settled) and "Voice Call" or "HiFi")
    if other and other.name ~= name then
      correction = { from = name, to = other }
      pick_pending = true
      correct_card ()
      return
    end
  end
  was.card = name
  settled = calls and in_call
  pick_pending = pick_pending or settled
  pick_current ()

  if not on_headset (name) then
    if before and on_headset (before) then
      recording = false
      set_call_mode (false)
    end
  elseif not headset () then
    set_profile (c, best (c, without_headset (verb ())))
  else
    linked = nil
    set_call_mode (true)
    open_link ()
  end
end

function headset_changed ()
  local c, profile = card_profile ()
  local mode = in_call_mode (headset ())
  if not profile or mode == was.headset then
    return
  end
  was.headset = mode
  local back = mode and asked == "back"
  asked = nil
  if back then
    set_call_mode (false)
  elseif mode and on_headset (profile.name) then
    open_link ()
  elseif mode then
    set_profile (c, best (c, named (verb () .. " (Bluetooth)")))
  elseif on_headset (profile.name) then
    linked = nil
    if in_call and headset () then	-- there is no music mode in a call
      set_call_mode (true)
    else
      recording, borrowed = false, false
      set_profile (c, best (c, without_headset (verb ())))
    end
  end
end

devices:connect ("object-added", function (_, device)
  local side = device.properties["device.name"] == CARD and "card" or
      device.properties["device.api"] == "bluez5" and "headset"
  if not side then
    return
  end
  device:connect ("params-changed", function (_, param)
    if param == "Profile" and side == "card" then
      card_changed ()
    elseif param == "Profile" then
      headset_changed ()
    elseif param == "Route" then
      follow_mute (side)
    end
  end)
  -- its profile was chosen before this script was loaded
  if side == "card" then
    Plugin.find ("standard-event-source"):call ("push-event", "select-profile", device, nil)
  end
end)
devices:connect ("object-removed", function (_, device)
  if device.properties["device.api"] == "bluez5" then
    music = headset () and music
    headset_changed ()
  end
end)

sinks:connect ("object-added", function ()
  correct_card ()
  pick_current ()
end)
sources:connect ("object-added", correct_card)

nodes:connect ("object-added", function (_, node)
  connect_nodes ()
  -- monitors/bluez.lua closes the link when a node of the headset stops
  if node.properties["node.name"]:find ("bluez_", 1, true) then
    node:connect ("state-changed", function ()
      if linked and headset () then
        set_link (headset (), true)
      end
    end)
  end
end)

streams:connect ("object-added", function ()
  local sink = metadata and metadata:find (0, "default.audio.sink")
  if not in_call and headset () and not in_call_mode (headset ()) and
      sink and sink:find ("bluez_output", 1, true) then
    recording = true
    set_call_mode (true)
  end
end)
streams:connect ("object-removed", function ()
  Core.timeout_add (1000, function ()
    if recording and streams:get_n_objects () == 0 then
      recording = false
      if not in_call then
        set_call_mode (false)
      end
    end
    return false
  end)
end)

function call_started ()
  local _, profile = card_profile ()
  in_call, settled, correction = true, false, nil
  borrowed = borrowed or not in_call_mode (headset ())
  before_call = {
    picked = metadata and metadata:find (0, PICKED),
    profile = profile and profile.name,
    wired = wired,
  }
end

function call_ended ()
  in_call, settled, pick_pending, correction = false, false, false, nil
  asked = asked and borrowed and "back" or asked
  borrowed = borrowed and in_call_mode (headset ())
  set_picked (before_call and before_call.picked)
end

mm = Plugin.find ("modem-manager")
if mm then
  mm:connect ("voice-call-start", call_started)
  mm:connect ("voice-call-stop", call_ended)
end

-- A call starts on headphones, then on the headset. Else only plugging in or out changes
-- the output, and only the user's pick does while the headset is in use
SimpleEventHook {
  name = "t585/keep-output",
  before = "device/find-calling-profile",
  interests = {
    EventInterest { Constraint { "event.type", "=", "select-profile" } },
  },
  execute = function (event)
    local device = event:get_subject ()
    if device.properties["device.name"] ~= CARD then
      return
    end
    local before = wired
    wired = best (device, has_headphones) ~= nil
    local profile = current (device)
    if in_call and not settled then
      event:set_data ("selected-profile", headset () and not wired and
          best (device, named ("Voice Call (Bluetooth)")) or best (device, without_headset ("Voice Call")))
    elseif profile and (in_call or not is_call (profile.name) and not before_call) and
        (wired == before or not wired and on_headset (profile.name)) then
      event:stop_processing ()
    end
  end
}:register ()

-- The card's end of the link counts as unplugged, so that desktops list the headset only
-- once. WirePlumber does not select what is unplugged
SimpleEventHook {
  name = "t585/select-headset-routes",
  after = "device/apply-route-props",
  before = "device/apply-routes",
  interests = {
    EventInterest {
      Constraint { "event.type", "=", "select-routes" },
      Constraint { "profile.active-device-ids", "is-present" },
    },
  },
  execute = function (event)
    local device = event:get_subject ()
    if device.properties["device.name"] ~= CARD then
      return
    end
    local info = devinfo:get_device_info (device)
    local selected = event:get_data ("selected-routes") or {}
    local theirs = headset () and routes (headset ()) or {}
    for _, id in ipairs (Json.Raw (event:get_properties ()["profile.active-device-ids"]):parse ()) do
      for _, ri in pairs (info.route_infos) do
        if on_headset (ri.name) and cutils.arrayContains (ri.devices, id) and
            (ri.profiles == nil or cutils.arrayContains (ri.profiles, info.active_profile)) then
          local other = theirs[ri.direction]
          selected[tostring (id)] = Json.Object {
            index = ri.index,
            props = Json.Object {
              mute = other ~= nil and other.props.mute == true,
              channelVolumes = Json.Array { 1.0, 1.0 },	-- the headset has its own
            },
          }:to_string ()
        end
      end
    end
    event:set_data ("selected-routes", selected)
  end
}:register ()

-- The user's output is one of the card. Each is a node of its own: the old one is gone
-- before the new one is there and picked, and another device would get the sound meanwhile
function card_is_picked ()
  local c, profile = card_profile ()
  local value = metadata and metadata:find (0, PICKED)
  return profile ~= nil and profile.name:find ("(", 1, true) ~= nil and not on_headset (profile.name) and
      value ~= nil and value:find (CARD_SINK, 1, true) ~= nil
end

SimpleEventHook {
  name = "t585/keep-default-on-card",
  after = "default-nodes/find-best-default-node",
  before = "default-nodes/apply-default-node",
  interests = {
    EventInterest {
      Constraint { "event.type", "=", "select-default-node" },
      Constraint { "default-node.type", "=", "audio.sink" },
    },
  },
  execute = function (event)
    if not card_is_picked () then
      return
    end
    -- a quick change of profiles can leave a dead node of an earlier one behind
    local wanted = sink_of (current (card ()).name)
    local nodes = event:get_data ("available-nodes")
    local newest = -1
    for _, node in ipairs (nodes and nodes:parse () or {}) do
      local serial = tonumber (node["object.serial"]) or 0
      if node["node.name"]:find (wanted, 1, true) == 1 and serial > newest then
        newest = serial
        event:set_data ("selected-node", node["node.name"])
      end
    end
    if newest < 0 then
      event:stop_processing ()
    end
  end
}:register ()

SimpleEventHook {
  name = "t585/wait-for-card",
  after = "linking/find-default-target",
  before = "linking/find-best-target",
  interests = {
    EventInterest {
      Constraint { "event.type", "=", "select-target" },
      Constraint { "media.class", "=", "Stream/Output/Audio" },
    },
  },
  execute = function (event)
    if not event:get_data ("target") and not event:get_subject ().properties["node.link-group"] and
        card_is_picked () then
      event:stop_processing ()
    end
  end
}:register ()

-- A headset starts with music, and the card without it. After a call the card stays on
-- a headset that was in its call mode before
SimpleEventHook {
  name = "t585/forget-call-profile",
  after = "device/find-stored-profile",
  before = { "device/find-preferred-profile", "device/find-best-profile", "device/apply-profile" },
  interests = {
    EventInterest { Constraint { "event.type", "=", "select-profile" } },
  },
  execute = function (event)
    local device = event:get_subject ()
    local profile = event:get_data ("selected-profile")
    local other = nil
    if device.properties["device.name"] == CARD then
      if in_call then
        return
      elseif in_call_mode (headset ()) and (recording or not borrowed) then
        other = best (device, named ("HiFi (Bluetooth)"))
      elseif before_call or profile and (is_call (profile.name) or on_headset (profile.name)) then
        -- desktops store what was picked during the call
        other = before_call and before_call.profile and before_call.wired == wired and
            not on_headset (before_call.profile) and best (device, named (before_call.profile)) or
            best (device, without_headset ("HiFi"))
      end
      before_call = nil
    elseif profile and device.properties["device.api"] == "bluez5" and is_call_mode (profile.name) and
        not in_call_mode (device) then
      other = best (device, is_music)
    end
    if other then
      event:set_data ("selected-profile", other)
    end
  end
}:register ()

-- Picking the headset when it is in its call mode already changes no profile. During a
-- call its music output means the call mode as well
if metadata then
  metadata:connect ("changed", function (_, _, key, _, value)
    if key ~= PICKED or not value then
      return
    end
    local own = own_picks[value]
    if own then
      own_picks[value] = own > 1 and own - 1 or nil
      return
    end
    pick_pending = pick_pending and value:find (CARD_SINK, 1, true) ~= nil
    if value:find ("bluez_output", 1, true) and (in_call or value:find ("input.bluez_output", 1, true)) then
      use_call_mode ()
    end
  end)
end

sinks:activate ()
sources:activate ()
nodes:activate ()
devices:activate ()
streams:activate ()
