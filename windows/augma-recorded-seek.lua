local mp = require 'mp'
local assdraw = require 'mp.assdraw'

local duration, position = 0, 0
local visible_until, dragging, target = 0, false, 0
local overlay = mp.create_osd_overlay('ass-events')
local last_x, last_y

local function geometry()
    local w, h = mp.get_osd_size()
    if not w or w < 240 or not h or h < 120 then return nil end
    return w, h, 42, w - 42, h - 110
end

local function clock(value)
    value = math.max(0, math.floor(value or 0))
    if value >= 3600 then
        return string.format('%d:%02d:%02d', math.floor(value / 3600), math.floor(value / 60) % 60, value % 60)
    end
    return string.format('%d:%02d', math.floor(value / 60), value % 60)
end

local function draw()
    local w, h, left, right, y = geometry()
    if not w or duration <= 0 or (not dragging and mp.get_time() > visible_until) then
        overlay:remove()
        return
    end
    local value = dragging and target or position
    local x = left + (right - left) * math.max(0, math.min(1, value / duration))
    local a = assdraw.ass_new()
    a:append('{\\an7\\bord0\\shad0\\1c&H202020&\\1a&H35&}')
    a:draw_start(); a:rect_cw(left, y - 4, right, y + 4); a:draw_stop()
    a:append('{\\1c&HFFFFFF&\\1a&H00&}')
    a:draw_start(); a:rect_cw(left, y - 3, x, y + 3); a:round_rect_cw(x - 7, y - 7, x + 7, y + 7, 7); a:draw_stop()
    a:append(string.format('{\\an1\\pos(%d,%d)\\fs17\\bord1\\1c&HFFFFFF&}%s', left, y - 12, clock(value)))
    a:append(string.format('{\\an3\\pos(%d,%d)\\fs17\\bord1\\1c&HFFFFFF&}%s', right, y - 12, clock(duration)))
    overlay.res_x, overlay.res_y, overlay.data = w, h, a.text
    overlay:update()
end

local function selected(x, left, right)
    return duration * math.max(0, math.min(1, (x - left) / (right - left)))
end

mp.observe_property('user-data/augma-recording/duration', 'number', function(_, value)
    duration = value or 0
    draw()
end)
mp.observe_property('user-data/augma-recording/position', 'number', function(_, value)
    position = value or 0
    draw()
end)

mp.set_key_bindings({{'MBTN_LEFT', function(event)
    if duration <= 0 then return end
    local _, _, left, right, y = geometry()
    local x, mouse_y = mp.get_mouse_pos()
    if not left or not x then return end
    if event.event == 'down' and x >= left and x <= right and math.abs(mouse_y - y) <= 14 then
        dragging = true
        target = selected(x, left, right)
    elseif event.event == 'up' and dragging then
        target = selected(x, left, right)
        dragging = false
        mp.commandv('script-message', 'augma-recorded-seek', tostring(target))
    end
    draw()
end, {complex = true}}}, 'augma-recorded-drag', 'force')

mp.enable_key_bindings('augma-recorded-drag', 'allow-vo-dragging+allow-hide-cursor')
mp.add_periodic_timer(0.1, function()
    local _, _, left, right, y = geometry()
    local x, mouse_y = mp.get_mouse_pos()
    if left and duration > 0 then
        mp.set_mouse_area(left, y - 14, right, y + 14, 'augma-recorded-drag')
        if x and (x ~= last_x or mouse_y ~= last_y) then
            visible_until = mp.get_time() + 3
            if dragging then target = selected(x, left, right) end
        end
    else
        mp.set_mouse_area(0, 0, 0, 0, 'augma-recorded-drag')
    end
    last_x, last_y = x, mouse_y
    draw()
end)
