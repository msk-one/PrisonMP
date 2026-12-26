-- hello: the resource from docs/resource-guide.md. It greets each player,
-- counts visits across server restarts, relays a wave to everyone and
-- exports the visit count to other resources.

local visits = prisonmp.getKvp('visits') or 0

local function nameOf(actor)
  return prisonmp.getPlayerName(actor) or ('Player ' .. actor)
end

prisonmp.on('resource_start', function()
  prisonmp.setGlobalState('hello.visits', visits)
  prisonmp.log('hello started, ' .. visits .. ' visits so far')
end)

prisonmp.on('player_ready', function(actor)
  visits = visits + 1
  prisonmp.setKvp('visits', visits)
  prisonmp.setGlobalState('hello.visits', visits)
  prisonmp.triggerClient('hello:greet', actor, 'Welcome, ' .. nameOf(actor))
end)

prisonmp.on('hello:wave', function(source)
  prisonmp.triggerClient('hello:greet', -1, nameOf(source) .. ' waves')
end)

prisonmp.registerCommand('visits', function(source)
  local text = 'Visits so far: ' .. visits
  if source == 0 then
    prisonmp.log(text)
  else
    prisonmp.triggerClient('hello:greet', source, text)
  end
end, false, 'how often players came by')

prisonmp.export('visits', function()
  return visits
end)
