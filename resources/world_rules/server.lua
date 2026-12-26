-- world_rules: the game speed a server starts with. It is set once, when the
-- first player after the start is ready. A speed somebody chose since, or a
-- pause, stays: also when players join and when the server starts again.
local speed = prisonmp.getConfig('speed')
local settled = false

prisonmp.on('resource_start', function()
    prisonmp.log('world_rules started, speed policy ' .. speed)
end)

prisonmp.on('player_ready', function(actor)
    if settled then
        return
    end
    local room = prisonmp.getGameSpeed()
    if room and room ~= 1 and room ~= speed then
        settled = true
        prisonmp.log('speed ' .. speed .. ' not applied: the room is at ' .. room)
    elseif prisonmp.setGameSpeed(speed) then
        settled = true
        prisonmp.emit('world_rules:speed', speed)
        prisonmp.log('speed ' .. speed .. ' applied for actor ' .. actor)
    else
        prisonmp.log('speed not applied for actor ' .. actor .. ': no ready world')
    end
end)

prisonmp.on('resource_stop', function()
    prisonmp.log('world_rules stopped')
end)
