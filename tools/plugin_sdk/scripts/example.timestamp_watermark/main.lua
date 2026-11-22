-- timestamp_watermark —— 在截图角落画半透明背景条 + 当前时间。
--
-- 这是一个 processor 脚本：script_host 会在 capture.pipeline 的处理阶段调用
-- process(img)，本脚本只用 img:drawRect / img:drawText 两个原语，不逐像素循环。
--
-- 时间来自宿主脚本 API host.time.format / host.time.now（0.3.x 起提供）。旧版
-- script_host 没有 host.time 时，脚本自动回落到 metadata.config 的 fallback_text，
-- 并在日志里提示一次，所以同一份脚本在旧宿主上也能加载（只是画占位文字）。
--
-- 修改后不会自动生效：v1 没有文件监听，发一次 script_host.reload（或重启宿主）。

local process_calls = 0
local clock_checked = false
local clock_available = false
local format_warned = false
local too_small_warned = false

local function log(message)
    host.log("info", "timestamp_watermark: " .. message)
end

local function warn(message)
    host.log("warn", "timestamp_watermark: " .. message)
end

-- ---------------------------------------------------------------------------
-- 配置读取（host.settings.get 的返回类型由 metadata.config.type 决定）
-- ---------------------------------------------------------------------------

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

-- ---------------------------------------------------------------------------
-- 时间：优先 host.time.format(fmt)，再退到 host.time.now() + format(fmt, epoch)
-- ---------------------------------------------------------------------------

local function detect_clock()
    if clock_checked then
        return clock_available
    end
    clock_checked = true
    clock_available = type(host.time) == "table" and type(host.time.format) == "function"
    if clock_available then
        log("host.time 可用，绘制真实时间")
    else
        warn("宿主 script_host 没有 host.time API（需要带时间 API 的版本），" ..
             "改用 fallback_text 占位；真实时间水印请升级宿主或改用原生插件")
    end
    return clock_available
end

local function current_time_text()
    local fmt = get_string("format", "%Y-%m-%d %H:%M:%S")
    if type(host.time) == "table" and type(host.time.format) == "function" then
        local ok, text = pcall(host.time.format, fmt)
        if ok and type(text) == "string" and text ~= "" then
            return text
        end
        -- format(fmt) 不可用/格式串非法时，用 now() + format(fmt, epoch) 再试一次。
        if type(host.time.now) == "function" then
            local ok_now, epoch = pcall(host.time.now)
            if ok_now and type(epoch) == "number" then
                local ok_fmt, text2 = pcall(host.time.format, fmt, epoch)
                if ok_fmt and type(text2) == "string" and text2 ~= "" then
                    return text2
                end
            end
        end
        if not format_warned then
            format_warned = true
            warn("host.time.format 调用失败（检查 format 配置），改用 fallback_text")
        end
    end
    return get_string("fallback_text", "Plugin-shot")
end

-- ---------------------------------------------------------------------------
-- 文字尺寸估算
--
-- img 没有"量文字宽度"的 API，背景条尺寸只能按经验估：CJK/全角 ≈ 1em，
-- ASCII ≈ 0.58em。估算偏小会让文字超出背景条，README 里写明了这个限制；
-- 需要像素级精确排版的场景用原生 image_processor。
-- ---------------------------------------------------------------------------

local function estimated_text_width(text, font_size)
    local width = 0
    for _, code in utf8.codes(text) do
        if code >= 0x2E80 then
            width = width + font_size
        else
            width = width + font_size * 0.58
        end
    end
    return math.floor(width + 0.5)
end

-- ---------------------------------------------------------------------------
-- 位置计算（返回背景条/文字块的左上角；调用方保证 bar_w/bar_h 不超过图片）
-- ---------------------------------------------------------------------------

local function resolve_origin(position, margin, bar_w, bar_h, img_w, img_h)
    local x = margin
    local y = margin
    if position == "top-right" then
        x = img_w - margin - bar_w
    elseif position == "bottom-left" then
        y = img_h - margin - bar_h
    elseif position == "bottom-right" then
        x = img_w - margin - bar_w
        y = img_h - margin - bar_h
    elseif position == "custom" then
        x = get_int("x", margin)
        y = get_int("y", margin)
    end
    -- 越界时贴边（drawRect 要求区域完整落在图内，不做静默裁剪）。
    x = math.max(0, math.min(x, img_w - bar_w))
    y = math.max(0, math.min(y, img_h - bar_h))
    return x, y
end

-- ---------------------------------------------------------------------------
-- process(img)：宿主流水线每处理一张图调用一次；失败请用 error()，不要静默吞掉
-- ---------------------------------------------------------------------------

function process(img)
    process_calls = process_calls + 1
    local img_w, img_h = img:width(), img:height()

    detect_clock()
    local text = current_time_text()
    if type(text) ~= "string" or text == "" then
        warn("时间文本为空，跳过本次水印")
        return
    end

    local font_size = math.max(8, math.min(2048, get_int("font_size", 32)))
    local padding = math.max(4, math.floor(font_size * 0.35 + 0.5))
    local bar_w = estimated_text_width(text, font_size) + padding * 2
    local bar_h = font_size + padding * 2
    if bar_w > img_w or bar_h > img_h then
        if not too_small_warned then
            too_small_warned = true
            warn("图片太小或文字太长（bar=" .. bar_w .. "x" .. bar_h .. "，img=" ..
                 img_w .. "x" .. img_h .. "），跳过水印")
        end
        return
    end

    local position = get_string("position", "bottom-right")
    local margin = math.max(0, get_int("margin", 24))
    local x, y = resolve_origin(position, margin, bar_w, bar_h, img_w, img_h)
    local use_background = get_bool("background", true)

    if use_background then
        local alpha = math.max(0, math.min(255, get_int("background_alpha", 150)))
        local bar_color = alpha << 24  -- 0xAARRGGBB：黑色 + 半透明
        local ok, err = img:drawRect(x, y, bar_w, bar_h, bar_color, true)
        if not ok then
            warn("drawRect 失败: " .. tostring(err))
            return
        end
    end

    -- 文字画在背景条内部（距左边/上边各 padding）；没有背景条时贴边裁剪由
    -- drawText 自己处理（只要求起点在图内）。
    local text_x = x + padding
    local text_y = y + padding
    if not use_background then
        text_x = math.max(0, math.min(text_x, img_w - 1))
        text_y = math.max(0, math.min(text_y, img_h - 1))
    end
    local ok_text, err_text = img:drawText(text_x, text_y, text, 0xFFFFFFFF, font_size)
    if not ok_text and process_calls <= 2 then
        warn("drawText 失败: " .. tostring(err_text))
    end

    if process_calls <= 2 then
        log("process #" .. process_calls .. " " .. img_w .. "x" .. img_h ..
            " position=" .. position .. " text=" .. text)
    end
end

function on_load()
    log("on_load")
end

function on_unload()
    log("on_unload")
end
