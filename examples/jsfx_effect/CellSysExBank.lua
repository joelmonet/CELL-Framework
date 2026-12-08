-- SPDX-License-Identifier: Apache-2.0
-- @slider 1:1<0,2,0.015625>Trim
-- @state initialized
-- @state program
-- @memory bank 4

function init()
    if initialized == 0 then
        initialized = 1
        program = 0
        index = 0
        while index < 4 do
            bank[index] = 64
            index = index + 1
        end
    end
end

function process_block()
    length = midi.receive_buffer()
    while length > 0 do
        if length >= 6 and midi.buffer[0] == 0xf0 and midi.buffer[1] == 0x7d
                and midi.buffer[2] == 0x43 and midi.buffer[3] == 0x4c then
            command = midi.buffer[4]
            if command == 1 and length == 11 then
                checksum = (midi.buffer[5] + midi.buffer[6] + midi.buffer[7] + midi.buffer[8]) & 0x7f
                if checksum == midi.buffer[9] then
                    index = 0
                    while index < 4 do
                        bank[index] = midi.buffer[5 + index]
                        index = index + 1
                    end
                end
            end
            if command == 2 and length == 6 then
                midi.buffer[4] = 1
                index = 0
                checksum = 0
                while index < 4 do
                    midi.buffer[5 + index] = bank[index]
                    checksum = checksum + bank[index]
                    index = index + 1
                end
                midi.buffer[9] = checksum & 0x7f
                midi.buffer[10] = 0xf7
                midi.send_buffer(11)
            end
            if command == 3 and length == 7 and midi.buffer[5] < 4 then
                program = midi.buffer[5]
            end
        else
            if midi.buffer[0] ~= 0xf0 then
                midi.send_buffer(length)
            end
        end
        length = midi.receive_buffer()
    end
    gain = slider1 * bank[math.max(0, math.min(3, math.floor(program)))] / 64
end

function process_sample()
    audio.left = audio.left * gain
    audio.right = audio.right * gain
end
