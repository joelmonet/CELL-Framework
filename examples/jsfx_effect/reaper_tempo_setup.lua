-- SPDX-License-Identifier: Apache-2.0
local r = reaper
local stage = assert(os.getenv("CELL_JSFX_QUALIFICATION_DIR"))
local format = assert(os.getenv("CELL_JSFX_QUALIFICATION_FORMAT"))

local function setup()
    local project = r.EnumProjects(-1)
    r.InsertTrackAtIndex(0, false)
    local track = assert(r.GetTrack(project, 0))
    r.SetOnlyTrackSelected(track)
    r.SetEditCurPos(0, false, false)
    assert(r.InsertMedia(stage .. "/input.wav", 0) > 0, "Could not insert the reference input")
    local item = assert(r.GetTrackMediaItem(track, 0))
    assert(r.SetMediaItemInfo_Value(item, "C_BEATATTACHMODE", 0))
    assert(r.SetMediaItemInfo_Value(item, "D_FADEINLEN", 0))
    assert(r.SetMediaItemInfo_Value(item, "D_FADEOUTLEN", 0))

    local fx = r.TrackFX_AddByName(track, format .. ": Cell JSFX Tempo Delay", false, -1)
    assert(fx >= 0, "REAPER could not load the " .. format .. " effect")
    local _, loadedFormat = r.TrackFX_GetNamedConfigParm(track, fx, "fx_type")
    assert(loadedFormat == format, "REAPER loaded a different plug-in format: " .. loadedFormat)
    assert(r.TrackFX_SetParamNormalized(track, fx, 0, 0.5), "Could not set quarter-note delay")
    assert(r.TrackFX_SetParamNormalized(track, fx, 1, 0.625), "Could not set wet mix")
    assert(r.TrackFX_SetParamNormalized(track, fx, 2, 1), "Could not enable calibration")

    assert(r.SetTempoTimeSigMarker(project, -1, 0, -1, -1, 120, 4, 4, false))
    assert(r.SetTempoTimeSigMarker(project, -1, 2, -1, -1, 90, 4, 4, false))
    local envelope = assert(r.GetFXEnvelope(track, fx, 1, true))
    assert(r.InsertEnvelopePoint(envelope, 0, 0.625, 1, 0, false, true))
    assert(r.InsertEnvelopePoint(envelope, 2.25, 0.375, 1, 0, false, true))
    r.Envelope_SortPoints(envelope)
    r.SetTrackAutomationMode(track, 1)

    r.GetSetProjectInfo(project, "PROJECT_SRATE", 48000, true)
    r.GetSetProjectInfo(project, "PROJECT_SRATE_USE", 1, true)
    r.GetSetProjectInfo(project, "RENDER_SRATE", 48000, true)
    r.GetSetProjectInfo(project, "RENDER_CHANNELS", 2, true)
    r.GetSetProjectInfo(project, "RENDER_BOUNDSFLAG", 0, true)
    r.GetSetProjectInfo(project, "RENDER_STARTPOS", 0, true)
    r.GetSetProjectInfo(project, "RENDER_ENDPOS", 4, true)
    r.GetSetProjectInfo(project, "RENDER_TAILFLAG", 0, true)
    r.GetSetProjectInfo_String(project, "RENDER_FORMAT", "ZXZhdxgAAA==", true)
    r.GetSetProjectInfo_String(project, "RENDER_FILE", stage, true)
    r.GetSetProjectInfo_String(project, "RENDER_PATTERN", format, true)
    return project, track, fx
end

local function finish(project, failure)
    local suffix = failure and "-failed.rpp" or ".rpp"
    r.Main_SaveProjectEx(project, stage .. "/" .. format .. suffix, 8)
    local result = assert(io.open(stage .. "/" .. format .. ".setup", "w"))
    result:write(failure or "PASS", "\n")
    result:close()
    r.Main_OnCommand(40004, 0)
end

r.defer(function()
    local ok, project, track, fx = pcall(setup)
    if not ok then
        finish(r.EnumProjects(-1), tostring(project))
        return
    end
    -- Give REAPER an audio callback to deliver the plug-in parameter edits
    -- before asking it to save. This also exercises the dummy device setup.
    r.OnPlayButton()
    local deadline = r.time_precise() + 5
    local calibrated = false
    local function awaitAudio()
        -- Turn the control off again before saving. The echo gains can
        -- survive the reopen only through the effect's private state.
        if not calibrated and r.GetPlayPosition() > 0.08 then
            if not r.TrackFX_SetParamNormalized(track, fx, 2, 0) then
                r.OnStopButton()
                finish(project, "Could not disable calibration")
                return
            end
            calibrated = true
            r.defer(awaitAudio)
        elseif calibrated and r.GetPlayPosition() > 0.16 then
            r.OnStopButton()
            r.defer(function() finish(project) end)
        elseif r.time_precise() > deadline then
            r.OnStopButton()
            finish(project, "REAPER did not advance using dummy audio")
        else
            r.defer(awaitAudio)
        end
    end
    r.defer(awaitAudio)
end)
