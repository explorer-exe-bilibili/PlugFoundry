-- tray_capture_action —— 用托盘命令 / 全局热键触发一次截图。
--
-- 动作脚本（不提供 shot.image_processor）：脚本只做两件事：
--   1) 用 host.lists.add 贡献 tray_command_list / hotkey_list 条目（宿主其它插件消费）；
--   2) 收到条目事件后 host.emit("capture.request", ...) 交给截图流水线。
-- 托盘点击与热键按下都由宿主对事件总线 publish 条目里的 "event"，脚本无需碰平台 API。
--
-- 注意：v1 没有配置热更新（改 tray/hotkey 开关后要 script_host.reload 或重启）。

local TRAY_EVENT = "example.tray_capture_action.capture"
local TRAY_ITEM_ID = "capture"
local HOTKEY_ITEM_ID = "capture"
local HOTKEY_COMBO = "Ctrl+Alt+F9"

local function log(message)
    host.log("info", "tray_capture_action: " .. message)
end

local function warn(message)
    host.log("warn", "tray_capture_action: " .. message)
end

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

-- 触发一次截图。区域模式发空的 region 请求（= 请开始框选，由 region_selector 消费）；
-- 整屏模式发空负载（流水线按"非 region = 整屏采集"处理）。
local function request_capture(source)
    local mode = get_string("capture_mode", "fullscreen")
    local payload = ""
    if mode == "region" then
        payload = '{"mode":"region"}'
    end
    local ok, err = host.emit("capture.request", payload)
    if not ok then
        warn("发布 capture.request 失败: " .. tostring(err))
        return
    end
    log("来源=" .. source .. "，已发布 capture.request（mode=" .. mode .. "）")
end

-- 顶层注册：托盘项/热键项的事件都会走到这里。
host.on(TRAY_EVENT, function()
    request_capture("托盘/热键")
end)

function on_load()
    if get_bool("tray", true) then
        -- label 是显示文本（脚本贡献的条目 i18n 解析受限，直接写中文最稳）。
        local items = '[{"id":"' .. TRAY_ITEM_ID .. '","label":"截图（脚本示例）",' ..
                      '"event":"' .. TRAY_EVENT .. '","data":"","order":75}]'
        local ok, err = host.lists.add("tray_command_list", items)
        if not ok then
            warn("贡献托盘命令失败: " .. tostring(err))
        end
    end
    if get_bool("hotkey", true) then
        -- combo 只是默认值：用户在设置页改过的值存 hotkey.main/<带前缀 id>，优先于它。
        local items = '[{"id":"' .. HOTKEY_ITEM_ID .. '","combo":"' .. HOTKEY_COMBO .. '",' ..
                      '"event":"' .. TRAY_EVENT .. '","data":"","label":"脚本截图热键"}]'
        local ok, err = host.lists.add("hotkey_list", items)
        if not ok then
            warn("贡献全局热键失败: " .. tostring(err))
        end
    end
    log("on_load（tray=" .. tostring(get_bool("tray", true)) ..
        " hotkey=" .. tostring(get_bool("hotkey", true)) ..
        " mode=" .. get_string("capture_mode", "fullscreen") .. "）")
end

function on_unload()
    -- 运行时自动撤回本脚本贡献的列表条目，这里不用手写 lists.remove。
    log("on_unload")
end
