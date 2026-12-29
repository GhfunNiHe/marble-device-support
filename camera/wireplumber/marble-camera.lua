-- SPDX-License-Identifier: MIT
-- GStreamer clients can keep the caps from device discovery for the life of
-- a node. Give an idle camera a fresh serial after its loopback is resized.
local log = Log.open_topic ("marble-camera")
local files = Plugin.find ("file-monitor-api")
local source = Plugin.find ("standard-event-source")
local nodes = source:call ("get-object-manager", "node")
local links = source:call ("get-object-manager", "link")
local cameras = {}

-- Resolve the device through the monitor so a removed camera or a seat
-- change can release both the device and its managed node.
local function current_node (camera)
  if cameras[camera.file] ~= camera or not camera.props then return end
  local device = camera.monitor:get_managed_object (camera.device_id)
  if device and device["bound-id"] == tonumber (camera.props["device.id"]) then
    return device:get_managed_object (camera.node_id), device
  end
end

local function unused (node)
  local id = node["bound-id"]
  local proxy = nodes:lookup { Constraint { "bound-id", "=", id, type = "gobject" } }
  if not proxy or proxy.state == "running" or proxy.state == "creating" then return false end
  return not links:lookup { Constraint { "link.output.node", "=", id, type = "pw-global" } }
end

local function refresh (camera)
  if not camera.pending or camera.busy then return end
  local old, device = current_node (camera)
  if not old or not unused (old) then return end

  camera.pending = false
  local node = Node ("spa-node-factory", camera.props)
  if not node then
    log:warning ("Cannot recreate " .. camera.props["node.name"])
    return
  end

  -- Keep the previous node until the replacement is ready. A client may
  -- have opened it or another turn may have arrived during activation.
  camera.busy = true
  node:activate (Features.ALL, function (_, err)
    camera.busy = false
    local current = current_node (camera) == old
    if err then
      log:warning ("Cannot activate " .. camera.props["node.name"] .. ": " .. err)
    elseif current and not camera.pending and unused (old) then
      device:store_managed_object (camera.node_id, node)
      old:deactivate (Features.ALL)
      return
    elseif current then
      camera.pending = true
    end
    node:deactivate (Features.ALL)
    refresh (camera)
  end)
end

SimpleEventHook {
  name = "marble/watch-camera",
  after = "monitor/v4l2/create-device",
  interests = {
    EventInterest { Constraint { "event.type", "=", "create-v4l2-device" } },
  },
  execute = function (event)
    local props = event:get_data ("device-properties")
    local path = props["device.sysfs.path"] or ""
    if not path:match ("^/devices/virtual/video4linux/video4[0-3]$") or
        not (props["device.product.name"] or ""):match ("^Marble ") then return end

    local file = "/sys" .. path .. "/uevent"
    cameras[file] = {
      file = file,
      monitor = event:get_subject (),
      device_id = event:get_data ("device-sub-id"),
    }
    files:call ("add-watch", file, "")
  end
}:register ()

SimpleEventHook {
  name = "marble/track-camera-node",
  after = "monitor/v4l2/create-node",
  interests = {
    EventInterest { Constraint { "event.type", "=", "create-v4l2-device-node" } },
  },
  execute = function (event)
    local props = event:get_data ("node-properties")
    if props["factory.name"] ~= "api.v4l2.source" or
        props["api.v4l2.cap.driver"] ~= "v4l2 loopback" then return end
    local device = event:get_subject ()
    local path = device.properties["device.sysfs.path"]
    local camera = path and cameras["/sys" .. path .. "/uevent"]
    if not camera or camera.monitor:get_managed_object (camera.device_id) ~= device then return end
    camera.node_id = event:get_data ("node-sub-id")
    camera.props = props:copy ()
    refresh (camera)
  end
}:register ()

-- notify_device() closes uevent for writing when the new format is ready.
files:connect ("changed", function (_, file, other, kind)
  local camera = cameras[file]
  if not camera then return end
  if kind == "deleted" and not GLib.access (file, "f") then
    files:call ("remove-watch", file)
    cameras[file] = nil
  elseif kind == "changes-done-hint" then
    camera.pending = true
    refresh (camera)
  end
end)

-- The bridge can finish before PipeWire reports the previous reader gone.
SimpleEventHook {
  name = "marble/refresh-idle-camera",
  interests = {
    EventInterest { Constraint { "event.type", "=", "link-removed" } },
    EventInterest {
      Constraint { "event.type", "in-list", "node-added", "node-state-changed" },
      Constraint { "media.class", "=", "Video/Source" },
    },
  },
  execute = function ()
    for _, camera in pairs (cameras) do refresh (camera) end
  end
}:register ()
