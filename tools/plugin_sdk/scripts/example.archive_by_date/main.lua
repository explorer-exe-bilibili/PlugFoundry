-- archive_by_date —— 截图完成后按日期归档（复制或移动）。
--
-- 动作脚本：订阅 capture.done 取截图路径，按日期子目录归档：
--   · copy（默认）：host.fs.read 读出来 + host.fs.write 写一份（fs 没有 copy API，
--     二进制安全：Lua string 是字节串，read/write 全程不转码）；
--   · move：host.fs.move（目标已存在会失败，本脚本先挑一个不冲突的名字）。
-- 日期优先用 host.time.format(folder_format)；旧宿主没有时间 API 时回退解析
-- image_saver 默认文件名里的 %Y%m%d（shot_20261123_010203.png）。
--
-- capture.done 的 path 不一定在 fs 白名单内（用户把保存目录改到别处时会被拒绝），
-- 失败只 WARN 不影响截图本身。重活（大文件/网络）应交给原生插件。

local RESULT_TOPIC = "example.archive_by_date.archived"
local FAIL_TOPIC = "example.archive_by_date.archive_failed"
local TRIGGER_TOPIC = "example.archive_by_date.archive_now"

local last_path = nil
local date_fallback_warned = false

local function log(message)
    host.log("info", "archive_by_date: " .. message)
end

local function warn(message)
    host.log("warn", "archive_by_date: " .. message)
end

local function get_string(key, fallback)
    local value = host.settings.get(key)
    if type(value) == "string" then
        return value
    end
    return fallback
end

-- JSON 转义（事件负载是 JSON 文本；Windows 路径含反斜杠，必须转义）。
local function json_escape(text)
    return (text:gsub("\\", "\\\\"):gsub('"', '\\"')
                :gsub("\n", "\\n"):gsub("\r", "\\r"):gsub("\t", "\\t"))
end

-- JSON 反转义：只处理 capture.done 里常见的 \\ \" \/ \n \r \t（路径里的控制字符）。
-- 注意 Lua 模式里反斜杠不是转义符（`%` 才是），所以匹配"一个反斜杠 + 任意字符"
-- 的模式文本是 `\(.)`，源码写成 '\\(.)'。
local function json_unescape(text)
    return (text:gsub('\\(.)', function(char)
        if char == "n" then return "\n" end
        if char == "r" then return "\r" end
        if char == "t" then return "\t" end
        if char == "b" then return "\b" end
        if char == "f" then return "\f" end
        return char
    end))
end

-- 从 capture.done 的 JSON 负载里取 path（负载无空格、path 一般不含引号）。
local function path_from_payload(payload)
    if type(payload) ~= "string" then
        return nil
    end
    local raw = payload:match('"path"%s*:%s*"([^"]*)"')
    if not raw then
        return nil
    end
    return json_unescape(raw)
end

local function file_name(path)
    local name = path:match("([^/\\]+)$")
    if name == nil or name == "" then
        return "capture.png"
    end
    return name
end

-- 回退：从 image_saver 默认文件名 shot_%Y%m%d_%H%M%S 里取 YYYY-MM-DD。
local function date_from_filename(name)
    local year, month, day = name:match("(%d%d%d%d)(%d%d)(%d%d)")
    if year == nil then
        return nil
    end
    return year .. "-" .. month .. "-" .. day
end

local function resolve_folder_name(name)
    local fmt = get_string("folder_format", "%Y-%m-%d")
    if type(host.time) == "table" and type(host.time.format) == "function" then
        local ok, text = pcall(host.time.format, fmt)
        if ok and type(text) == "string" and text ~= "" then
            return text
        end
    end
    local fallback = date_from_filename(name)
    if fallback ~= nil then
        if not date_fallback_warned then
            date_fallback_warned = true
            warn("宿主 script_host 没有可用 host.time，改用文件名日期 " .. fallback ..
                 "（folder_format 被忽略）")
        end
        return fallback
    end
    if not date_fallback_warned then
        date_fallback_warned = true
        warn("宿主 script_host 没有可用 host.time，文件名里也没有日期，归档到 unknown-date/")
    end
    return "unknown-date"
end

local function destination_root()
    local configured = get_string("destination", "")
    if configured == "" then
        return host.paths.data() .. "/archive"
    end
    return configured
end

-- 目标重名时追加 _1.._999（fs.move 目标存在会失败，复制则尽量不覆盖）。
local function unique_target(folder, name)
    local target = folder .. "/" .. name
    if not host.fs.exists(target) then
        return target
    end
    local stem, extension = name:match("^(.+)(%.[^%.]+)$")
    if stem == nil then
        stem, extension = name, ""
    end
    for index = 1, 999 do
        local candidate = folder .. "/" .. stem .. "_" .. index .. extension
        if not host.fs.exists(candidate) then
            return candidate
        end
    end
    return nil
end

local function emit_failure(reason, source)
    host.emit(FAIL_TOPIC, '{"ok":false,"reason":"' .. json_escape(reason) ..
                          '","source":"' .. json_escape(source or "") .. '"}')
end

local function archive(path, trigger)
    if type(path) ~= "string" or path == "" then
        local reason = "没有可归档的截图路径（触发：" .. trigger .. "）"
        warn(reason)
        emit_failure(reason, "")
        return false
    end

    local name = file_name(path)
    local folder = destination_root() .. "/" .. resolve_folder_name(name)
    local ok_dir, err_dir = host.fs.mkdir(folder)
    if not ok_dir then
        local reason = "创建归档目录失败: " .. tostring(err_dir)
        warn(reason)
        emit_failure(reason, path)
        return false
    end

    local target = unique_target(folder, name)
    if target == nil then
        local reason = "目标目录里同名文件太多: " .. folder
        warn(reason)
        emit_failure(reason, path)
        return false
    end

    local mode = get_string("mode", "copy")
    local ok, err
    if mode == "move" then
        ok, err = host.fs.move(path, target)
    else
        local data, read_err = host.fs.read(path)
        if not data then
            local reason = "读取源图失败（保存目录可能不在 fs 白名单内）: " ..
                           tostring(read_err)
            warn(reason)
            emit_failure(reason, path)
            return false
        end
        ok, err = host.fs.write(target, data)
    end
    if not ok then
        local reason = "归档失败: " .. tostring(err)
        warn(reason)
        emit_failure(reason, path)
        return false
    end

    log("已" .. (mode == "move" and "移动" or "复制") .. " " .. path .. " -> " .. target ..
        "（触发：" .. trigger .. "）")
    host.emit(RESULT_TOPIC, '{"ok":true,"mode":"' .. json_escape(mode) ..
                            '","source":"' .. json_escape(path) ..
                            '","dest":"' .. json_escape(target) .. '"}')
    return true
end

-- 正式入口：每次截图落盘后归档。
host.on("capture.done", function(payload)
    local path = path_from_payload(payload)
    if path ~= nil then
        last_path = path
    end
    archive(last_path, "capture.done")
end)

-- 手动/自动化入口：负载可以是 {"path":"..."}，也可以是裸路径；空负载归档最近一张。
host.on(TRIGGER_TOPIC, function(payload)
    local path = nil
    if type(payload) == "string" and payload ~= "" then
        if payload:sub(1, 1) == "{" then
            path = path_from_payload(payload)
            if path == nil then
                path = (payload:match('"path"%s*:%s*"([^"]*)"'))
            end
        else
            path = payload
        end
    end
    if path == nil or path == "" then
        path = last_path
    end
    archive(path, TRIGGER_TOPIC)
end)

function on_load()
    log("on_load（mode=" .. get_string("mode", "copy") ..
        " destination=" .. (get_string("destination", "") == "" and "<数据目录>/archive"
                            or get_string("destination", "")) ..
        " folder_format=" .. get_string("folder_format", "%Y-%m-%d") .. "）")
end

function on_unload()
    log("on_unload")
end
