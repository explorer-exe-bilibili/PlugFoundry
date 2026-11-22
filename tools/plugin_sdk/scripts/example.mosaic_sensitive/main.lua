-- mosaic_sensitive —— 对截图指定区域打马赛克（隐私信息遮蔽）。
--
-- processor 脚本：只调用 img:mosaic 一个原语，区域优先"右下角矩形"，也支持
-- 底部整条与自定义矩形。区域会被夹到图片边界内；完全在图外时跳过并 WARN。
--
-- 修改后不会自动生效：v1 没有文件监听，发一次 script_host.reload（或重启宿主）。

local process_calls = 0
local skipped_warned = false

local function log(message)
    host.log("info", "mosaic_sensitive: " .. message)
end

local function warn(message)
    host.log("warn", "mosaic_sensitive: " .. message)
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

local function get_int(key, fallback)
    local value = host.settings.get(key)
    if type(value) == "number" then
        return math.floor(value)
    end
    if type(value) == "string" then
        return tonumber(value) or fallback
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

-- 计算实际马赛克区域，并把区域夹到图内（img:mosaic 要求区域完整落在图内）。
-- 返回 x, y, w, h；区域不可用时返回 nil。
local function resolve_region(img_w, img_h)
    local mode = get_string("region", "bottom-right")
    local width = get_int("width", 420)
    local height = get_int("height", 160)
    local x, y, w, h

    if mode == "bottom-strip" then
        w = img_w
        h = height
        x = 0
        y = img_h - h
    elseif mode == "custom" then
        w = width
        h = height
        x = get_int("x", 0)
        y = get_int("y", 0)
    else  -- bottom-right（缺省/未知值都走这里，坏配置不至于让脚本罢工）
        w = width
        h = height
        x = img_w - w
        y = img_h - h
    end

    if w <= 0 or h <= 0 then
        return nil
    end
    -- 夹到图内：右下角/底部条在小图上自然缩小，自定义区域越界部分裁掉。
    if x < 0 then
        w = w + x
        x = 0
    end
    if y < 0 then
        h = h + y
        y = 0
    end
    if x + w > img_w then
        w = img_w - x
    end
    if y + h > img_h then
        h = img_h - y
    end
    if w < 2 or h < 2 then
        return nil
    end
    return x, y, w, h
end

function process(img)
    process_calls = process_calls + 1
    local img_w, img_h = img:width(), img:height()

    local x, y, w, h = resolve_region(img_w, img_h)
    if x == nil then
        if not skipped_warned then
            skipped_warned = true
            warn("区域为空或图片太小（img=" .. img_w .. "x" .. img_h .. "），跳过马赛克")
        end
        return
    end

    local block = math.max(2, math.min(128, get_int("block", 16)))
    local ok, err = img:mosaic(x, y, w, h, block)
    if not ok then
        warn("mosaic 失败: " .. tostring(err))
        return
    end

    if process_calls <= 2 then
        log("process #" .. process_calls .. " " .. img_w .. "x" .. img_h ..
            " region=" .. get_string("region", "bottom-right") ..
            " rect=" .. x .. "," .. y .. " " .. w .. "x" .. h .. " block=" .. block)
    end
end

function on_load()
    log("on_load")
end

function on_unload()
    log("on_unload")
end
