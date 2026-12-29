local toolName = "TNS|DSM VTX|TNE"

-- Spektrum VTX control on a MULTI-Module (DSM): sets a video transmitter's
-- band, channel, power and pit mode, as the VTX menu of Spektrum radios does:
-- change the values, then SEND. The VTX is a Spektrum one (SPMVT1000) or any
-- that a Betaflight flight controller drives (Spektrum VTX control).
-- SEND passes the 2 VTX words (0xE0xx, Betaflight's io/spektrum_vtx_control.h
-- layout: band<<5|channel and pit<<4|region<<3|power) to the module over the
-- DSM Lua buffer: "DSM", 0x70, 'V', the words' 4 bytes. The module (DSM_VTX in
-- _Config.h) puts them in the last 2 slots of 4 frames, 264 ms apart.
-- Status: the VTX's own settings from its telemetry (Spektrum device 0x0D),
-- read over EdgeTX's raw DSM telemetry buffer ("STR", EdgeTX 2.10 and later)
-- when the flight controller and receiver send it.

local VTX_I2C = 0x0D
local colorLcd = type(lcd.RGB) == "function"

local BANDS = { "Fatshark", "Race", "E", "B", "A" }
local SHORT = { "F", "R", "E", "B", "A" }
local FREQS = {
  { 5740, 5760, 5780, 5800, 5820, 5840, 5860, 5880 },
  { 5658, 5695, 5732, 5769, 5806, 5843, 5880, 5917 },
  { 5705, 5685, 5665, 5645, 5885, 5905, 5925, 5945 },
  { 5733, 5752, 5771, 5790, 5809, 5828, 5847, 5866 },
  { 5865, 5845, 5825, 5805, 5785, 5765, 5745, 5725 },
}
-- The radio's menu: its values on air (1 = 1-14 mW and 7 = manual not offered)
local POWERS = { { 2, "1-25 mW" }, { 3, "26-99 mW" }, { 4, "100-299 mW" },
                 { 5, "300-600 mW" }, { 6, "601+ mW" }, { 0, "Inhibit" } }
local POWER_NAMES = { [0] = "Off", "1-14 mW", "1-25 mW", "26-99 mW", "100-299 mW",
                      "300-600 mW", "601+ mW", "Manual" }
local MODES = { "Race", "Pit" }

local band, chan, power, mode = 2, 1, 1, 1   -- indexes in the tables above
local sel, edit, blink = 1, false, 0
local LINES = 5                              -- Band, Channel, Power, Mode, SEND
local status, statusTime = "", 0
local sending = nil                          -- getTime() of SEND, until the radio took it
local vtx = nil                              -- last VTX telemetry { band, chan, pit, power }
local vtxTime = 0
local dsm = false                            -- a MULTI-Module set to DSM

local function byte(s) return string.byte(s) end

local function findDsm()
  for idx = 0, 1 do
    local m = model.getModule(idx)
    if m and m.protocol == 6 then return true end  -- MULTI protocol DSM
  end
  return false
end

-- Header written last: the radio never sees a half-written buffer
local function listen()
  multiBuffer(0, 0)
  multiBuffer(3, VTX_I2C)
  multiBuffer(4, 0)
  multiBuffer(1, byte("T"))
  multiBuffer(2, byte("R"))
  multiBuffer(0, byte("S"))
end

local function send()
  local a = (band - 1) * 32 + (chan - 1)
  local b = (mode - 1) * 16 + POWERS[power][1]
  multiBuffer(0, 0)
  multiBuffer(4, byte("V"))
  multiBuffer(5, 0xE0)
  multiBuffer(6, a)
  multiBuffer(7, 0xE0)
  multiBuffer(8, b)
  multiBuffer(9, 0)
  multiBuffer(3, 0x70)
  multiBuffer(1, byte("S"))
  multiBuffer(2, byte("M"))
  multiBuffer(0, byte("D"))
  sending = getTime()
end

local function setStatus(text)
  status, statusTime = text, getTime()
end

-- The radio clears byte 3 once it passed the 7 bytes to the module
local function poll()
  if sending then
    if multiBuffer(3) == 0 then
      sending = nil
      setStatus("Sent")
      listen()
    elseif getTime() - sending > 100 then
      sending = nil
      setStatus("Not sent: DSM?")
      listen()
    end
  elseif multiBuffer(4) == VTX_I2C then
    -- [5] sID, [6] band, [7] channel, [8] pit, [9] power, [10..11] mW, [12] region
    vtx = { band = multiBuffer(6), chan = multiBuffer(7), pit = multiBuffer(8), power = multiBuffer(9) }
    multiBuffer(4, 0)
    if vtxTime == 0 and vtx.band < #BANDS and vtx.chan < 8 then
      -- First status: start from the VTX's settings
      band, chan, mode = vtx.band + 1, vtx.chan + 1, vtx.pit == 1 and 2 or 1
      for i, p in ipairs(POWERS) do
        if p[1] == vtx.power then power = i end
      end
    end
    vtxTime = getTime()
  end
  if status ~= "" and getTime() - statusTime > 300 then status = "" end
end

local function wrap(v, n, dir)
  return (v - 1 + dir) % n + 1
end

local function lineText(i)
  if i == 1 then return "Band", (band) .. " - " .. BANDS[band] end
  if i == 2 then return "Channel", chan .. "  " .. FREQS[band][chan] .. " MHz" end
  if i == 3 then return "Power", POWERS[power][2] end
  if i == 4 then return "Mode", MODES[mode] end
  return "SEND", ""
end

-- The VTX's status (telemetry within the last 5 s): 2 texts
local function vtxText(short)
  if not vtx or getTime() - vtxTime > 500 then return nil end
  local b, c = vtx.band + 1, vtx.chan + 1
  local freq = (FREQS[b] and FREQS[b][c]) and (" " .. FREQS[b][c]) or ""
  local name = (short and SHORT[b] or BANDS[b]) or "?"
  return name .. (short and "" or " ") .. c .. freq,
         (POWER_NAMES[vtx.power] or "?") .. " " .. (vtx.pit == 1 and "Pit" or "Race")
end

local function handleEvent(event)
  local nextEvent = edit and EVT_VIRTUAL_INC or EVT_VIRTUAL_NEXT
  local prevEvent = edit and EVT_VIRTUAL_DEC or EVT_VIRTUAL_PREV
  if event == nextEvent or event == prevEvent then
    local dir = event == nextEvent and 1 or -1
    if not edit then
      sel = wrap(sel, LINES, dir)
    elseif sel == 1 then band = wrap(band, #BANDS, dir)
    elseif sel == 2 then chan = wrap(chan, 8, dir)
    elseif sel == 3 then power = wrap(power, #POWERS, dir)
    elseif sel == 4 then mode = wrap(mode, #MODES, dir)
    end
  elseif event == EVT_VIRTUAL_ENTER then
    if sel == LINES then
      if not dsm then setStatus("No MULTI DSM module")
      elseif not sending then send() end
    else
      edit = not edit
    end
  end
end

local function drawTitle(title)
  if colorLcd and lcd.drawFilledRectangle then
    lcd.drawFilledRectangle(0, 0, LCD_W, 30, COLOR_THEME_SECONDARY1)
    lcd.drawText(3, 5, title, COLOR_THEME_PRIMARY2)
  elseif lcd.drawScreenTitle then
    lcd.drawScreenTitle(title, 0, 0)
  else
    lcd.drawText(0, 0, title, INVERS)
  end
end

local function draw()
  lcd.clear()
  drawTitle("DSM VTX")
  local font = colorLcd and 0 or SMLSIZE
  local y = colorLcd and 40 or 10
  local dy = colorLcd and 26 or 9
  local labelX = colorLcd and 10 or 2
  local valueX = colorLcd and 110 or 38
  if status ~= "" then
    lcd.drawText(LCD_W - 2, colorLcd and 5 or 0, status,
      (colorLcd and COLOR_THEME_PRIMARY2 or SMLSIZE + INVERS) + RIGHT)
  end
  for i = 1, LINES do
    local attr = font
    if i == sel then
      attr = attr + INVERS
      if edit then
        blink = (blink + 1) % 30
        if blink > 15 then attr = font end
      end
    end
    local label, value = lineText(i)
    local yy = y + (i - 1) * dy
    if i == LINES then
      lcd.drawText(valueX, yy, label, attr)
    else
      lcd.drawText(labelX, yy, label, font)
      lcd.drawText(valueX, yy, value, attr)
    end
  end
  local s1, s2 = vtxText(not colorLcd)
  if colorLcd then
    -- a status column as the radio's, or below on narrow screens
    local x, sy = LCD_W - 170, y
    if LCD_W < 400 then x, sy = labelX, y + LINES * dy + 10 end
    lcd.drawText(x, sy, "VTX status", font)
    lcd.drawText(x, sy + dy, s1 or "no telemetry", font)
    if s2 then lcd.drawText(x, sy + 2 * dy, s2, font) end
  elseif s1 then
    lcd.drawText(2, LCD_H - 7, "VTX " .. s1 .. " " .. s2, SMLSIZE)
  end
end

local function init()
  dsm = findDsm()
  listen()
  if multiBuffer(0) ~= byte("S") then error("Not enough memory!") end
end

local function run(event)
  if event == nil then
    error("Cannot be run as a model script!")
    return 2
  elseif event == EVT_VIRTUAL_EXIT then
    if edit then
      edit = false
    else
      -- free the buffer for other scripts (a SEND not passed on yet still goes)
      if not sending then multiBuffer(0, 0) end
      return 2
    end
  end
  poll()
  handleEvent(event)
  draw()
  return 0
end

return { init = init, run = run }
