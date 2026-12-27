-- empty_shell: the smallest game mode. It welcomes each player, shows the
-- house rules on /rules, and does nothing else. Copy the folder under your
-- own name and grow your mode from here: docs/resource-guide.md shows how,
-- docs/resource-api.md lists every function and event.

local WELCOME = 'Welcome. Type /rules to read how this server plays.'
local RULES = {
  'Build together and talk before you tear something down.',
  'Admins set the speed and may pause.',
  'The prison is saved every few minutes and goes on when you leave.',
}

prisonmp.on('player_ready', function(actor)
  prisonmp.triggerClient('empty_shell:welcome', actor, WELCOME)
end)

prisonmp.registerCommand('rules', function(source)
  if source == 0 then
    for _, line in ipairs(RULES) do prisonmp.log(line) end
  else
    prisonmp.triggerClient('empty_shell:rules', source, RULES)
  end
end, false, 'the house rules of this server')

-- Where a mode usually starts: the game tells you what happens in the prison.
-- prisonmp.on('day_changed', function(day) end)
-- prisonmp.on('misconduct', function(prisoner, kind, quantity, x, y) end)
-- prisonmp.on('riot_changed', function(active, prisoners) end)
