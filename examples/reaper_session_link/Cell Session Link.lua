-- SPDX-License-Identifier: Apache-2.0
local r = reaper
local function notice(text)
    r.ShowMessageBox(text, "CELL Session Link", 0)
end

if not r.APIExists("CELL_JSFX_Open") then
    notice("Install the reaper_cell_session_link extension and restart REAPER.")
    return
end

local ok, input = r.GetUserInputs("CELL Session Link", 3,
    "Link slot (1-65535),Send JSFX to CELL (0 or 1),CELL publisher token (optional),extrawidth=160",
    "1,1,")
if not ok then return end
local slotText, sendText, token = input:match("^%s*(%d+)%s*,%s*([01])%s*,%s*([^,%s]*)%s*$")
local slot = tonumber(slotText)
if not slot or slot < 1 or slot > 65535 or (sendText == "0" and token == "") then
    notice("Choose a slot from 1 to 65535 and at least one direction.")
    return
end

-- gmem names are process-wide. Reserve each slot for one relay.
local section, key = "CellSessionLink_v1", tostring(slot)
if r.HasExtState(section, key) then
    notice("This slot already has a relay. Use a different slot.")
    return
end

local project = r.EnumProjects(-1)
local sender = sendText == "1" and r.CELL_JSFX_Open("") or 0
local receiver = token ~= "" and r.CELL_JSFX_Open(token) or 0
if (sendText == "1" and sender == 0) or (token ~= "" and receiver == 0) then
    if sender ~= 0 then r.CELL_JSFX_Close(sender) end
    if receiver ~= 0 then r.CELL_JSFX_Close(receiver) end
    notice("Could not open the requested Session Link. Check the publisher token.")
    return
end

local outbound, inbound = 2 * slot, 2 * slot + 1
local radix, timeout, interval = 16777216, 0.25, 1 / 30
r.SetExtState(section, key, "active", false)
r.gmem_attach(section)
if receiver ~= 0 then r.gmem_write(inbound, 0) end

local previous = r.gmem_read(outbound)
local lastInput, lastTick, revision = -math.huge, -math.huge, 0
local cleared = true
r.atexit(function()
    if sender ~= 0 then r.CELL_JSFX_Close(sender) end
    if receiver ~= 0 then
        r.CELL_JSFX_Close(receiver)
        r.gmem_attach(section)
        r.gmem_write(inbound, 0)
    end
    r.DeleteExtState(section, key, false)
end)

if sender ~= 0 then
    r.ShowConsoleMsg("CELL Session Link slot " .. slot .. " publisher token: " .. r.CELL_JSFX_Token(sender) .. "\n")
end

local function poll()
    if r.EnumProjects(-1) ~= project then return end
    local now = r.time_precise()
    if now - lastTick >= interval then
        lastTick = now
        r.gmem_attach(section)
        if sender ~= 0 then
            local word = r.gmem_read(outbound)
            if word ~= previous and word >= radix and word < radix * radix and word == math.floor(word) then
                previous = word
                r.CELL_JSFX_Send(sender, (word % radix) / (radix - 1))
            end
        end
        if receiver ~= 0 then
            local value = r.CELL_JSFX_Receive(receiver)
            if value >= 0 and value <= 1 then
                lastInput = now
                revision = revision % (radix - 1) + 1
                r.gmem_write(inbound, revision * radix + math.floor(value * (radix - 1) + 0.5))
                cleared = false
            elseif not cleared and (value == -2 or now - lastInput >= timeout) then
                r.gmem_write(inbound, 0)
                cleared = true
            end
        end
    end
    r.defer(poll)
end
poll()
