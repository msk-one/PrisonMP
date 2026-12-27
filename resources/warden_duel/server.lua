-- warden_duel: a competitive game mode for two wardens. The prison is split
-- down the middle; the first player to be ready runs the west half, the
-- second the east half. Incidents, deaths and escapes cost the warden whose
-- half they happen in; seized contraband earns a little. Each game day the
-- warden with more points wins the day, and the first to win three days
-- wins the match.

local POINTS = {
  Murder = -100, EscapeAttempt = -50, SeriousInjury = -30, InjuredStaff = -20,
  InjuredPrisoner = -10, Destruction = -5, Intoxicated = -5, ProducedNarcotics = -5,
  Complaint = -2, ContrabandWeapons = 5, ContrabandTools = 5,
  ContrabandNarcotics = 5, ContrabandLuxuries = 2,
}
local DEATH, ESCAPE, DAYS_TO_WIN = -100, -150, 3

local split = 50
local sides = { west = { name = 'West', actor = nil, day = 0, wins = 0 },
                east = { name = 'East', actor = nil, day = 0, wins = 0 } }
local winner = nil

local function sideAt(x)
  if x == nil or x < 0 then return nil end
  return x < split and sides.west or sides.east
end

local function sideOf(actor)
  if sides.west.actor == actor then return sides.west end
  if sides.east.actor == actor then return sides.east end
  return nil
end

local function publish()
  for key, side in pairs(sides) do
    prisonmp.setGlobalState('wd.' .. key, string.format('%s|%s|%d|%d', side.name,
      side.actor and prisonmp.getPlayerName(side.actor) or 'open', side.day, side.wins))
  end
  prisonmp.setGlobalState('wd.split', split)
  prisonmp.setGlobalState('wd.winner', winner or '')
end

local function tell(text)
  prisonmp.log(text)
  prisonmp.triggerClient('warden_duel:notice', -1, text)
end

local function charge(side, points, what, x, y)
  if not side or winner then return end
  side.day = side.day + points
  publish()
  tell(string.format('%s: %s at %.0f, %.0f, %+d', side.name, what, x, y, points))
  if side.actor then prisonmp.triggerClient('warden_duel:last', side.actor, x, y) end
end

prisonmp.on('resource_start', function()
  local width = tonumber(prisonmp.worldValue('NumCellsX'))
  if width and width > 0 then split = math.floor(width / 2) end
  publish()
end)

prisonmp.on('player_ready', function(actor)
  if sideOf(actor) then return end
  local side = (not sides.west.actor and sides.west) or (not sides.east.actor and sides.east) or nil
  if side then
    side.actor = actor
    prisonmp.setPlayerState(actor, 'wd.side', side.name)
    publish()
    tell(prisonmp.getPlayerName(actor) .. ' runs the ' .. side.name .. ' half')
  end
end)

prisonmp.on('player_left', function(actor)
  local side = sideOf(actor)
  if side then
    side.actor = nil
    publish()
    tell(side.name .. ' warden left; the half is open')
  end
end)

prisonmp.on('misconduct', function(prisoner, kind, quantity, x, y)
  charge(sideAt(x), POINTS[kind] or -1, kind, x, y)
end)

prisonmp.on('prisoner_died', function(prisoner, x, y) charge(sideAt(x), DEATH, 'prisoner death', x, y) end)
prisonmp.on('staff_died', function(staff, x, y) charge(sideAt(x), DEATH, 'staff death', x, y) end)
prisonmp.on('prisoner_escaped', function(prisoner, x, y) charge(sideAt(x), ESCAPE, 'escape', x, y) end)

prisonmp.on('riot_changed', function(active, prisoners)
  if active and prisoners > 0 then tell('Riot: ' .. prisoners .. ' prisoners rioting') end
end)

local function endDay(day)
  if winner then return end
  local w, e = sides.west, sides.east
  local text
  if w.day == e.day then
    text = string.format('Day %d: a draw at %+d', math.max(day - 1, 0), w.day)
  else
    local best = w.day > e.day and w or e
    best.wins = best.wins + 1
    text = string.format('Day %d: %s wins the day, %+d to %+d (%d of %d)', math.max(day - 1, 0), best.name,
      math.max(w.day, e.day), math.min(w.day, e.day), best.wins, DAYS_TO_WIN)
    if best.wins >= DAYS_TO_WIN then winner = best.name end
  end
  w.day, e.day = 0, 0
  publish()
  tell(text)
  if winner then tell(winner .. ' warden wins the match') end
end

prisonmp.on('day_changed', endDay)

prisonmp.registerCommand('duel', function(source, args)
  if source == 0 and args[1] == 'reset' then
    for _, side in pairs(sides) do side.day, side.wins = 0, 0 end
    winner = nil
    publish()
  elseif source == 0 and args[1] == 'day' then
    endDay(0)
  end
  local text = string.format('West %+d (%d wins), East %+d (%d wins), split at x %d%s', sides.west.day,
    sides.west.wins, sides.east.day, sides.east.wins, split, winner and (', winner ' .. winner) or '')
  if source > 0 then prisonmp.triggerClient('warden_duel:notice', source, text) else prisonmp.log(text) end
end, false, 'the score of the duel')
