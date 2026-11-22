-- event_logger —— 事件日志助手：把宿主事件写进日志，并用托盘命令自测。
--
-- 动作脚本，演示三件"简单插件"常做的事：
--   1) 订阅事件（capture.done / capture.failed / lists.changed / 自定义主题）；
--   2) 用 metadata.config + host.settings.get 读配置；
--   3) 用 metadata.i18n + host.i18n.text 取当前语言的脚本名。
-- 托盘命令（host.lists.add）让用户不用命令行也能触发一次自测事件。

local PING_TOPIC = "example.event_logger.ping"
local PONG_TOPIC = "example.event_logger.pong"
local captures = 0
local pings = 0

local function get_bool(key, fallback)
    local value = host.settings.get(key)
    if type(value) == "boolean" then
        return value
    end
    if type(value) == "string" then
        return value == "1" or value == "true"
    end
    return fallback
end

local function get_string(key, fallback)
    local value = host.settings.get(key)
    if type(value) == "string" then
        return value
    end
    return fallback
end

local function display_name()
    return host.i18n.text("name", "event_logger")
end

local function log(message)
    host.log(get_string("level", "info"),
             get_string("prefix", "event_logger") .. ": " .. message)
end

local function warn(message)
    host.log("warn", get_string("prefix", "event_logger") .. ": " .. message)
end

-- JSON 转义：事件负载是 JSON 文本，脚本名可能含引号/反斜杠。
local function json_escape(text)
    return (text:gsub("\\", "\\\\"):gsub('"', '\\"')
                :gsub("\n", "\\n"):gsub("\r", "\\r"):gsub("\t", "\\t"))
end

host.on("capture.done", function(payload)
    captures = captures + 1
    log("capture.done #" .. captures .. ": " .. tostring(payload))
end)

host.on("capture.failed", function(payload)
    warn("capture.failed: " .. tostring(payload))
end)

host.on("lists.changed", function(payload)
    if get_bool("log_lists", false) then
        log("lists.changed: " .. tostring(payload))
    end
end)

-- 托盘命令触发的自测事件：写日志 + 回一条 pong（自动化可用 --expect 等它）。
host.on(PING_TOPIC, function(payload)
    pings = pings + 1
    local detail = (payload ~= nil and payload ~= "") and payload or "{}"
    log("收到 ping #" .. pings .. ": " .. detail .. "（脚本名=" .. display_name() .. "）")
    local ok, err = host.emit(PONG_TOPIC, '{"count":' .. pings ..
                              ',"name":"' .. json_escape(display_name()) .. '"}')
    if not ok then
        warn("发布 pong 失败: " .. tostring(err))
    end
end)

function on_load()
    local items = '[{"id":"ping","label":"记录一次测试事件","event":"' .. PING_TOPIC ..
                  '","data":"","order":90}]'
    local ok, err = host.lists.add("tray_command_list", items)
    if not ok then
        warn("贡献托盘命令失败: " .. tostring(err))
    end
    log("on_load（脚本名=" .. display_name() .. "，level=" ..
        get_string("level", "info") .. "，log_lists=" ..
        tostring(get_bool("log_lists", false)) .. "）")
end

function on_unload()
    log("on_unload")
end
