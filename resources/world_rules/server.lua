-- world_rules: applies the configured game speed whenever a player is ready.
local speed = prisonmp.getConfig('speed')

prisonmp.on('resource_start', function()
    prisonmp.log('world_rules started, speed policy ' .. speed)
end)

prisonmp.on('player_ready', function(actor)
    if prisonmp.setGameSpeed(speed) then
        prisonmp.emit('world_rules:speed', speed)
        prisonmp.log('speed ' .. speed .. ' applied for actor ' .. actor)
    else
        prisonmp.log('speed not applied for actor ' .. actor .. ': no ready world')
    end
end)

prisonmp.on('resource_stop', function()
    prisonmp.log('world_rules stopped')
end)
