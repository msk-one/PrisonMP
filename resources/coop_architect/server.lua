-- coop_architect: a co-op game mode. Everyone builds one prison together.
-- Wardens set the pace; everybody else changes the speed by vote. A panel
-- says who is in, what day it is and how the prison is doing, and each new
-- day starts with a report.
--   /vote 0|1|2|3   ask for a speed (0 pauses); the others answer
--   /vote yes|no    answer the vote that is open
--   /status         show or hide the panel
-- A warden is a player the server allows coop.warden or command.speed
-- (add_ace in server.conf). A warden's vote decides at once.
-- Change the three settings below to taste; this file is yours once you copy
-- the folder under another name. It asks for world.edit only to read the day.

local SPEED_VOTES = true     -- false leaves the speed to wardens
local VOTE_SECONDS = 45      -- how long a vote stays open
local WELCOME = 'Co-op Architect: one prison, built together. /vote 2 asks for double speed.'

local day, deaths, escapes, riots = 0, 0, 0, 0
local vote = nil             -- { speed, by, yes = {actor = true}, no = {...}, timer }

local function nameOf(actor)
  return prisonmp.getPlayerName(actor) or ('Player ' .. actor)
end

local function isWarden(actor)
  return actor == 0 or prisonmp.isAllowed(actor, 'coop.warden') or prisonmp.isAllowed(actor, 'command.speed')
end

local function tell(actor, text)
  if actor == 0 then
    prisonmp.log(text)
  else
    prisonmp.triggerClient('coop_architect:notice', actor, text)
  end
end

local function tellAll(text)
  prisonmp.log(text)
  prisonmp.triggerClient('coop_architect:notice', -1, text)
end

local function speedName(speed)
  return speed == 0 and 'paused' or (speed .. 'x')
end

-- What every game's panel shows.
local function publish()
  local players = prisonmp.getPlayers() or {}
  local names = {}
  for _, actor in ipairs(players) do
    names[#names + 1] = nameOf(actor) .. (isWarden(actor) and ' (warden)' or '')
  end
  prisonmp.setGlobalState('ca.players', table.concat(names, ', '))
  prisonmp.setGlobalState('ca.day', day)
  prisonmp.setGlobalState('ca.deaths', deaths)
  prisonmp.setGlobalState('ca.escapes', escapes)
  prisonmp.setGlobalState('ca.riots', riots)
  if vote then
    local yes, no = 0, 0
    for _ in pairs(vote.yes) do yes = yes + 1 end
    for _ in pairs(vote.no) do no = no + 1 end
    prisonmp.setGlobalState('ca.vote', string.format('%s asks for %s: %d yes, %d no of %d',
      nameOf(vote.by), speedName(vote.speed), yes, no, #players))
  else
    prisonmp.setGlobalState('ca.vote', '')
  end
end

local function closeVote(text)
  if not vote then return end
  if vote.timer then prisonmp.clearTimer(vote.timer) end
  vote = nil
  publish()
  if text then tellAll(text) end
end

local function applySpeed(speed, why)
  if prisonmp.setGameSpeed(speed) then
    closeVote('Speed is ' .. speedName(speed) .. ': ' .. why)
  else
    closeVote('The speed could not be set to ' .. speedName(speed) .. '. A player on an older PrisonMP cannot follow a pause or 3x.')
  end
end

-- More than half of the players in the room decide either way.
local function count()
  if not vote then return end
  local players = prisonmp.getPlayers() or {}
  local yes, no = 0, 0
  for _, actor in ipairs(players) do
    if vote.yes[actor] then yes = yes + 1 elseif vote.no[actor] then no = no + 1 end
  end
  if yes * 2 > #players then
    applySpeed(vote.speed, 'the vote passed, ' .. yes .. ' of ' .. #players)
  elseif no * 2 >= #players then
    closeVote('The vote for ' .. speedName(vote.speed) .. ' did not pass.')
  else
    publish()
  end
end

prisonmp.registerCommand('vote', function(source, args)
  local word = args[1]
  if source == 0 then return tell(source, 'Votes are for players. Use the speed command here.') end
  if word == 'yes' or word == 'no' then
    if not vote then return tell(source, 'No vote is open. /vote 2 starts one for double speed.') end
    vote.yes[source], vote.no[source] = nil, nil
    vote[word][source] = true
    if word == 'yes' and isWarden(source) then
      return applySpeed(vote.speed, nameOf(source) .. ' decided')
    end
    return count()
  end
  local speed = word and word:match('^[0-3]$') and tonumber(word)
  if not speed then return tell(source, 'Use /vote 0, 1, 2 or 3 to ask for a speed, /vote yes or /vote no to answer.') end
  if isWarden(source) then return applySpeed(speed, nameOf(source) .. ' set it') end
  if not SPEED_VOTES then return tell(source, 'On this server only wardens set the speed.') end
  if speed == prisonmp.getGameSpeed() then return tell(source, 'The speed already is ' .. speedName(speed) .. '.') end
  if vote then return tell(source, 'A vote is open already. Answer it with /vote yes or /vote no.') end
  vote = { speed = speed, by = source, yes = { [source] = true }, no = {} }
  vote.timer = prisonmp.setTimeout(VOTE_SECONDS * 1000, function()
    if vote then
      vote.timer = nil
      closeVote('The vote for ' .. speedName(vote.speed) .. ' ran out.')
    end
  end)
  tellAll(nameOf(source) .. ' asks for ' .. speedName(speed) .. '. /vote yes or /vote no, ' .. VOTE_SECONDS .. ' seconds.')
  count()
end, false, 'ask for a game speed (0 to 3), or answer with yes or no')

-- The day comes with day_changed at midnight. Until then the game that runs
-- the prison is asked, so a prison loaded on day 12 says so at once.
local function readDay()
  prisonmp.thread(function()
    local ok, minutes = prisonmp.getGameTime()
    if ok and type(minutes) == 'number' and minutes >= 0 then
      day = math.floor(minutes / 1440) + 1
      publish()
    end
  end)
end

prisonmp.on('resource_start', publish)
prisonmp.on('simulator_elected', readDay)

prisonmp.on('player_ready', function(actor)
  tell(actor, WELCOME)
  if day == 0 then readDay() end
  publish()
  count()
end)

prisonmp.on('player_left', function(actor)
  if vote then
    vote.yes[actor], vote.no[actor] = nil, nil
    if vote.by == actor then
      closeVote('The vote ended: the player who asked left.')
    end
  end
  publish()
  count()
end)

prisonmp.on('day_changed', function(newDay)
  tellAll(string.format('Day %d begins. So far: %d deaths, %d escapes, %d riots.', newDay, deaths, escapes, riots))
  day = newDay
  publish()
end)

prisonmp.on('deaths_changed', function(total)
  deaths = total
  publish()
end)

prisonmp.on('prisoner_escaped', function()
  escapes = escapes + 1
  publish()
end)

-- The game reports every change in the number of rioters; a riot counts once.
local rioting = false

prisonmp.on('riot_changed', function(active)
  if active == rioting then return end
  rioting = active
  if active then
    riots = riots + 1
    tellAll('A riot has started.')
  else
    tellAll('The riot is over.')
  end
  publish()
end)
