-- quiet_shift: a co-op game mode. The players run the prison together and
-- score points for quiet hours; incidents from the game's misconduct reports
-- and deaths cost points; contraband the staff seize earns a little. At the
-- end of each game day the day's points pay out as a cash bonus.

local POINTS = {
  Murder = -100, EscapeAttempt = -50, SeriousInjury = -30, InjuredStaff = -20,
  InjuredPrisoner = -10, Destruction = -5, Intoxicated = -5, ProducedNarcotics = -5,
  Complaint = -2, ContrabandWeapons = 5, ContrabandTools = 5,
  ContrabandNarcotics = 5, ContrabandLuxuries = 2,
}
local QUIET_HOUR = 2
local DEATH = -100
local CASH_PER_POINT = 50

local score, today, dayPoints, quiet, deaths, last = 0, 0, 0, 0, nil, 'none yet'
local lastPrisoner, lastX, lastY = nil, nil, nil

local function publish()
  prisonmp.setGlobalState('qs.score', score)
  prisonmp.setGlobalState('qs.today', today)
  prisonmp.setGlobalState('qs.day_points', dayPoints)
  prisonmp.setGlobalState('qs.quiet', quiet)
  prisonmp.setGlobalState('qs.last', last)
end

local function add(points)
  score = score + points
  dayPoints = dayPoints + points
end

local function tell(text)
  prisonmp.log(text)
  prisonmp.triggerClient('quiet_shift:notice', -1, text)
end

prisonmp.on('resource_start', publish)

prisonmp.on('misconduct', function(prisoner, kind, quantity, x, y)
  local points = POINTS[kind] or -1
  add(points)
  today = today + 1
  if points < 0 then quiet = 0 end
  last = string.format('%s (%+d)', kind, points)
  if prisoner > 0 then lastPrisoner = prisoner end
  if x >= 0 then lastX, lastY = x, y end
  publish()
  tell(string.format('Incident: %s, prisoner %d at %.0f, %.0f, %+d points', kind, prisoner, x, y, points))
end)

prisonmp.on('deaths_changed', function(total)
  local died = deaths and math.max(total - deaths, 0) or 1
  deaths = total
  if died == 0 then return end
  add(DEATH * died)
  quiet = 0
  last = string.format('death (%+d)', DEATH * died)
  publish()
  tell(string.format('A death in the prison (total %d), %+d points', total, DEATH * died))
end)

prisonmp.on('hour_changed', function(day, hour)
  quiet = quiet + 1
  add(QUIET_HOUR)
  publish()
end)

prisonmp.on('day_changed', function(day)
  local points, incidents = dayPoints, today
  today, dayPoints = 0, 0
  publish()
  if points <= 0 then
    tell(string.format('Day %d over: %d incidents, %+d points, no bonus', day - 1, incidents, points))
    return
  end
  prisonmp.thread(function()
    local ok, money = prisonmp.getMoney()
    local bonus = points * CASH_PER_POINT
    if ok and prisonmp.setMoney(money + bonus) then
      tell(string.format('Day %d over: %d incidents, %+d points, bonus $%d', day - 1, incidents, points, bonus))
    end
  end)
end)

prisonmp.on('quiet_shift:locate', function(source)
  if not lastPrisoner then
    prisonmp.triggerClient('quiet_shift:notice', source, 'No incident to locate yet')
    return
  end
  prisonmp.thread(function()
    local ok, x, y = prisonmp.getObjectPosition(lastPrisoner)
    if ok and x then
      prisonmp.triggerClient('quiet_shift:goto', source, x, y, lastPrisoner, 'now')
    elseif lastX then
      prisonmp.triggerClient('quiet_shift:goto', source, lastX, lastY, lastPrisoner, 'at the incident')
    else
      prisonmp.triggerClient('quiet_shift:notice', source, 'Prisoner ' .. lastPrisoner .. ' not found')
    end
  end)
end)

prisonmp.registerCommand('shift', function(source, args)
  if args[1] == 'reset' and source == 0 then
    score, today, dayPoints, quiet, last = 0, 0, 0, 0, 'none yet'
    publish()
  elseif args[1] == 'award' and source == 0 and tonumber(args[2]) then
    add(math.floor(tonumber(args[2])))
    last = 'operator award'
    publish()
  end
  local text = string.format('score %d, today %d incidents (%+d), quiet hours %d, last %s', score, today, dayPoints,
    quiet, last)
  if source > 0 then prisonmp.triggerClient('quiet_shift:notice', source, text) else prisonmp.log(text) end
end, false, 'the score of this shift')
