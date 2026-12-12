-- world_rules client: records the speed policy the server applied. The game
-- speed itself comes from the replicated stock operation, not from here.
prisonmp.on('world_rules:speed', function(speed)
    prisonmp.log('server speed policy ' .. speed)
end)

prisonmp.on('resource_stop', function()
    prisonmp.log('world_rules client stopped')
end)
