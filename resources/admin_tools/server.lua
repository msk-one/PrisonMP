-- admin_tools: chat commands for the players you trust with them.
--   /money              the prison's balance
--   /money AMOUNT       set it; +AMOUNT and -AMOUNT add and take
--   /research           what is researched and what is left
--   /research NAME      finish one item, and whatever it requires
--   /research all       finish everything
--   /spawn TYPE         an object under your mouse, such as /spawn Bed
--   /remove             the object under your mouse, never a person
--   /goto PLAYER        look where that player looks (name or number)
--   /lockdown on|off    lock every door, or end it
--   /calm               every rioting prisoner gives up
--   /riot or /riot N    every prisoner starts a riot, or N of them
--   /build, /ib         finish everything that waits to be built; players
--                       who may use it also get a "Build now" button
--   /auto wire          cables to everything that uses power
--   /auto water         pipes to everything that uses water
--   /cleanup prisoners  every prisoner leaves the prison
--   /cleanup people     everyone leaves: prisoners, staff, visitors, dogs
--   /cleanup unknown    objects of mods this server does not run go
--   /cleanup map        both of these: an imported prison down to its map
--   /cleanup buildings  everything built goes: objects, walls and floors
--   /time HH or HH:MM   run the clock ahead to that time
-- Every command is restricted: a player needs command.money for /money and so
-- on (add_ace in server.conf). The console may use those that need no mouse.
-- Only the one who typed a command sees its answer. When it changed the prison
-- for everybody, the others are told who did what. The text at the end of
-- each registerCommand is what /help shows to players who may use it.

local MAX_MONEY = 100000000

local function tell(source, text)
  if source == 0 then
    prisonmp.log(text)
  else
    prisonmp.triggerClient('admin_tools:notice', source, text:sub(1, 200))
  end
end

-- What a command changed for everybody is said to the other players too, so
-- nobody wonders why the prison just changed.
local function announce(source, text)
  local who = source == 0 and 'The server' or prisonmp.getPlayerName(source) or 'Player ' .. source
  for _, actor in ipairs(prisonmp.getPlayers()) do
    if actor ~= source then prisonmp.triggerClient('admin_tools:notice', actor, (who .. ' ' .. text):sub(1, 200)) end
  end
end

-- The world is changed by the game that runs the prison, and it can say no.
local function refused(source, what, why)
  why = tostring(why)
  if why:find('needs a newer PrisonMP', 1, true) then
    why = 'the player whose game runs the prison has to update PrisonMP'
  elseif why == 'unavailable' then
    why = 'nobody is playing'
  end
  tell(source, what .. ' failed: ' .. why)
end

prisonmp.registerCommand('money', function(source, args)
  prisonmp.thread(function()
    local ok, money = prisonmp.getMoney()
    if not ok or not money then return refused(source, 'Reading the balance', money) end
    local word = args[1]
    if not word then
      return tell(source, string.format('Balance: $%.0f', money))
    end
    local amount = word:match('^[+-]?%d+$') and tonumber(word)
    if not amount then
      return tell(source, 'Use /money AMOUNT, /money +AMOUNT or /money -AMOUNT')
    end
    local target = word:match('^[+-]') and money + amount or amount
    target = math.max(-MAX_MONEY, math.min(MAX_MONEY, target))
    local set, done = prisonmp.setMoney(target)
    if not set or not done then return refused(source, 'Setting the balance', done) end
    announce(source, string.format('set the balance to $%.0f (was $%.0f)', target, money))
    tell(source, string.format('Balance: $%.0f (was $%.0f)', target, money))
  end)
end, true, 'show the balance; AMOUNT sets it, +AMOUNT and -AMOUNT change it')

-- Names in lines of about 80 characters.
local function wrap(lines, label, names)
  local line = label .. ' (' .. #names .. '):'
  for _, name in ipairs(names) do
    if #line + #name > 80 then
      lines[#lines + 1] = line
      line = '   '
    end
    line = line .. ' ' .. name
  end
  lines[#lines + 1] = line
end

local function listResearch(source, items)
  local done, left = {}, {}
  for _, item in ipairs(items) do
    if item.done then
      done[#done + 1] = item.name
    elseif item.progress > 0 then
      left[#left + 1] = string.format('%s %d%%', item.name, math.floor(item.progress * 100))
    else
      left[#left + 1] = item.name
    end
  end
  local lines = {}
  wrap(lines, 'Researched', done)
  wrap(lines, 'Left', left)
  if source == 0 then
    for _, line in ipairs(lines) do prisonmp.log(line) end
  else
    prisonmp.triggerClient('admin_tools:research', source, lines)
  end
end

prisonmp.registerCommand('research', function(source, args)
  -- "guard towers", "GuardTowers" and "guardtowers" are the same item.
  local wanted = table.concat(args):lower()
  prisonmp.thread(function()
    local ok, items = prisonmp.getResearch()
    if not ok then return refused(source, 'Reading the research', items) end
    if wanted == '' or wanted == 'list' then return listResearch(source, items) end

    local finished
    if wanted == 'all' then
      ok, finished = prisonmp.completeAllResearch()
    else
      local name
      for _, item in ipairs(items) do
        if item.name:lower() == wanted then name = item.name end
      end
      if not name then return tell(source, 'No such research. /research lists the names') end
      ok, finished = prisonmp.completeResearch(name)
    end
    if not ok then return refused(source, 'Research', finished) end

    if #finished == 0 then
      tell(source, 'Already researched')
    elseif #finished > 5 then
      announce(source, 'finished ' .. #finished .. ' research items')
      tell(source, 'Researched ' .. #finished .. ' items')
    else
      announce(source, 'finished research: ' .. table.concat(finished, ', '))
      tell(source, 'Researched ' .. table.concat(finished, ', '))
    end
  end)
end, true, 'show the research; NAME finishes one item, all finishes everything')
-- Only a player's own game knows where the mouse and the camera are, so the
-- server asks it and goes on when the answer comes. waiting[actor][what] holds
-- what to do with each answer, oldest first: a game answers in the order it
-- was asked, so two commands that ask the same player both get theirs. An
-- answer nobody asked for does nothing.
local waiting = {}
local MAX_WAITING = 8

local function askPlace(actor, what, go)
  waiting[actor] = waiting[actor] or {}
  local queue = waiting[actor][what] or {}
  waiting[actor][what] = queue
  if #queue >= MAX_WAITING then return go(nil, nil) end
  queue[#queue + 1] = go
  prisonmp.triggerClient('admin_tools:where', actor, what)
end

prisonmp.on('admin_tools:here', function(actor, what, x, y)
  local queue = waiting[actor] and waiting[actor][what]
  local go = queue and table.remove(queue, 1)
  if not go then return end
  if type(x) ~= 'number' or type(y) ~= 'number' or x < 0 or y < 0 or x > 1024 or y > 1024 then
    x, y = nil, nil
  end
  go(x, y)
end)

prisonmp.on('player_left', function(actor) waiting[actor] = nil end)

local function atMouse(source, go)
  if source == 0 then return tell(source, 'This command needs a player\'s mouse') end
  askPlace(source, 'mouse', function(x, y)
    if not x then return tell(source, 'Point at the prison with your mouse') end
    prisonmp.thread(function() go(x, y) end)
  end)
end

prisonmp.registerCommand('spawn', function(source, args)
  local kind = args[1]
  if not kind or not kind:match('^[%w_]+$') or #kind > 64 then return tell(source, 'Use /spawn TYPE, such as /spawn Bed') end
  atMouse(source, function(x, y)
    -- The game's names start with a capital: Bed, Fire, Prisoner, Knife.
    local typed = kind
    local ok, id = prisonmp.spawnObject(kind, x, y)
    if ok and not id and kind:match('^%l') then
      kind = kind:sub(1, 1):upper() .. kind:sub(2)
      ok, id = prisonmp.spawnObject(kind, x, y)
    end
    if not ok then return refused(source, 'Spawning', id) end
    if not id then
      return tell(source, 'The game has no object called ' .. typed .. '. Names are as the game writes them, such as Bed, Fire, Prisoner or Knife')
    end
    tell(source, string.format('Spawned %s at %d, %d', kind, math.floor(x), math.floor(y)))
  end)
end, true, 'put an object, a prisoner or a fire under your mouse, such as /spawn Bed')

prisonmp.registerCommand('remove', function(source)
  atMouse(source, function(x, y)
    local ok, near = prisonmp.findObjectsAt(x, y, 1.5)
    if not ok then return refused(source, 'Looking', near) end
    for _, object in ipairs(near) do
      if not object.person then
        local done, gone = prisonmp.deleteObject(object.id)
        if not done then return refused(source, 'Removing', gone) end
        return tell(source, 'Removed ' .. object.type)
      end
    end
    tell(source, 'There is no object under your mouse')
  end)
end, true, 'remove the object under your mouse')

local function findPlayer(text)
  for _, actor in ipairs(prisonmp.getPlayers()) do
    if tostring(actor) == text or (prisonmp.getPlayerName(actor) or ''):lower() == text:lower() then return actor end
  end
end

prisonmp.registerCommand('goto', function(source, args)
  if source == 0 then return tell(source, 'This command needs a player\'s camera') end
  local target = #args > 0 and findPlayer(table.concat(args, ' '))
  if not target then return tell(source, 'Use /goto PLAYER with a name or number of somebody here') end
  askPlace(target, 'camera', function(x, y)
    if x then prisonmp.triggerClient('admin_tools:look', source, x, y) end
    tell(source, x and 'Looking where ' .. prisonmp.getPlayerName(target) .. ' looks' or 'That player has no view yet')
  end)
end, true, 'look where a player looks')

prisonmp.registerCommand('lockdown', function(source, args)
  local on = args[1] == 'on'
  if not on and args[1] ~= 'off' then return tell(source, 'Use /lockdown on or /lockdown off') end
  prisonmp.thread(function()
    local ok, why = prisonmp.setLockdown(on)
    if not ok then return refused(source, 'The lockdown', why) end
    announce(source, on and 'started a lockdown' or 'ended the lockdown')
    tell(source, on and 'Lockdown: every door is locked' or 'The lockdown is over')
  end)
end, true, 'on locks every door, off ends it')

prisonmp.registerCommand('calm', function(source)
  prisonmp.thread(function()
    local ok, calmed = prisonmp.calmRiot()
    if not ok then return refused(source, 'Calming', calmed) end
    if calmed > 0 then announce(source, 'ended the riot') end
    tell(source, calmed == 0 and 'Nobody is rioting'
      or calmed .. ' prisoners gave up. They may riot again if the cause is still there')
  end)
end, true, 'make every rioting prisoner give up')

prisonmp.registerCommand('riot', function(source, args)
  local count = 0
  if args[1] then count = tonumber(args[1]) end
  if not count or count ~= math.floor(count) or count < (args[1] and 1 or 0) or count > 10000 then
    return tell(source, 'Use /riot for every prisoner or /riot NUMBER for that many')
  end
  prisonmp.thread(function()
    local ok, started = prisonmp.startRiot(count)
    if not ok then return refused(source, 'The riot', started) end
    if started == 0 then return tell(source, 'Nobody is free to start a riot') end
    announce(source, 'started a riot of ' .. started .. (started == 1 and ' prisoner' or ' prisoners'))
    tell(source, started .. (started == 1 and ' prisoner riots' or ' prisoners riot') .. '. /calm ends it')
  end)
end, true, 'start a riot with every prisoner, or with the number you give')

-- The simulating game finishes a hundred jobs a call and reports each one to
-- the server, so a big plan goes in rounds with a pause. What a finished job
-- uncovers, the lights of a room whose walls just went up, joins the queue a
-- moment later, on the game's own next look at its building sites: two
-- seconds without a job end it.
local BUILD_PAUSE_MS = 400
local BUILD_ROUNDS = 600
local BUILD_EMPTY_ROUNDS = 5
local building = false

local function build(source)
  if building then return tell(source, 'A /build is already running') end
  building = true
  prisonmp.thread(function()
    local total, empty, failed = 0, 0, nil
    -- Whatever goes wrong in a round, the next /build may run.
    pcall(function()
      for round = 1, BUILD_ROUNDS do
        local ok, finished = prisonmp.finishBuilding()
        if not ok then failed = finished break end
        total = total + finished
        empty = finished == 0 and empty + 1 or 0
        if empty >= BUILD_EMPTY_ROUNDS or (total == 0 and round == 1) then break end
        if round == 1 and finished >= 100 then tell(source, 'Building. A big plan takes a moment') end
        prisonmp.wait(BUILD_PAUSE_MS)
      end
    end)
    -- What was built this way needs no concrete, bricks or steel, and its
    -- objects need no second one in a box: the trucks that would bring them
    -- only block the road for the prisoners' bus.
    local stacks = 0
    if total > 0 then
      pcall(function()
        for round = 1, BUILD_ROUNDS do
          local ok, removed, more = prisonmp.cancelDeliveries()
          if not ok then break end
          stacks = stacks + removed
          if not more then break end
          prisonmp.wait(BUILD_PAUSE_MS)
        end
      end)
    end
    building = false
    if failed and total == 0 then return refused(source, 'Building', failed) end
    if total > 0 then announce(source, 'finished everything that waited to be built') end
    tell(source, total == 0 and 'Nothing waits to be built'
      or total .. (total == 1 and ' building job' or ' building jobs') .. ' finished'
        .. (stacks > 0 and '. ' .. stacks .. (stacks == 1 and ' delivery' or ' deliveries') .. ' for them called off' or ''))
  end)
end

prisonmp.registerCommand('build', build, true, 'finish everything that waits to be built, installed or dismantled')
prisonmp.registerCommand('ib', build, true, 'instant build, the short name of /build')

-- A "Build now" button for the players who may use /build. It does what the
-- command does, and the server asks for the right again when it is pressed.
prisonmp.on('player_ready', function(actor)
  if prisonmp.isAllowed(actor, 'command.build') then
    prisonmp.triggerClient('admin_tools:build_button', actor)
  end
end)

prisonmp.on('admin_tools:build_now', function(actor)
  if not prisonmp.isAllowed(actor, 'command.build') then
    return tell(actor, 'You are not allowed to use /build.')
  end
  build(actor)
end)

-- The ground is cleared in boxes: one chunk on the simulating game may only
-- do so much at once. Objects and prisoners go 300 at a time with a pause,
-- because the game reports each one to the server.
local CLEAR_BOX = 24
local REMOVE_PAUSE_MS = 500
local REMOVE_ROUNDS = 400

-- Calls remove until nothing is left. The count, and why it stopped early.
local function removeAll(source, remove)
  local total = 0
  for round = 1, REMOVE_ROUNDS do
    local ok, removed, more = remove()
    if not ok then return total, removed end
    total = total + removed
    if not more then break end
    if round == 1 then tell(source, 'Cleaning up. A big prison takes a while') end
    prisonmp.wait(REMOVE_PAUSE_MS)
  end
  return total
end

-- The natives take coordinates up to here.
local MAX_CLEAR_SIZE = 1025

local function cleanupBuildings(source)
  local ok, width, height = prisonmp.getWorldSize()
  if not ok or not height then return refused(source, 'The cleanup', width) end
  if width > MAX_CLEAR_SIZE or height > MAX_CLEAR_SIZE then return tell(source, 'This prison is too big to clear') end
  local objects, failed = removeAll(source, prisonmp.removeObjects)
  local cells = 0
  for x = 0, width - 1, CLEAR_BOX do
    for y = 0, height - 1, CLEAR_BOX do
      if failed then break end
      local done, changed = prisonmp.clearGround(x, y, math.min(x + CLEAR_BOX, width) - 1, math.min(y + CLEAR_BOX, height) - 1)
      if done then cells = cells + changed else failed = changed end
    end
  end
  if objects + cells == 0 then
    if failed then return refused(source, 'The cleanup', failed) end
    return tell(source, 'Nothing is built here')
  end
  -- Said first: the game does not pass that many changed cells on, so the
  -- others load the prison again now, and nothing reaches a player who is
  -- loading. That holds for a cleanup that stopped halfway too.
  announce(source, 'removed everything that was built. The prison loads again')
  tell(source, 'Removed ' .. objects .. ' objects and cleared ' .. cells .. ' cells. The prison loads again for everyone else')
  if failed then refused(source, 'The rest of the cleanup', failed) end
  prisonmp.reloadPlayers()
end

local function cleanupPrisoners(source)
  local removed, failed = removeAll(source, prisonmp.removePrisoners)
  if removed == 0 then
    if failed then return refused(source, 'The cleanup', failed) end
    return tell(source, 'There are no prisoners')
  end
  announce(source, 'removed every prisoner')
  tell(source, removed .. (removed == 1 and ' prisoner' or ' prisoners') .. ' removed')
  if failed then refused(source, 'The rest of the cleanup', failed) end
end

local function cleanupPeople(source)
  local removed, failed = removeAll(source, prisonmp.removePeople)
  if removed == 0 then
    if failed then return refused(source, 'The cleanup', failed) end
    return tell(source, 'There is nobody in the prison')
  end
  announce(source, 'removed everyone from the prison')
  tell(source, removed .. (removed == 1 and ' person' or ' people') .. ' removed')
  if failed then refused(source, 'The rest of the cleanup', failed) end
end

-- What a prison's mods would have been, on a server that does not run them.
local function cleanupUnknown(source)
  local removed, failed = removeAll(source, prisonmp.removeUnknownObjects)
  if removed == 0 then
    if failed then return refused(source, 'The cleanup', failed) end
    return tell(source, 'Every object in the prison is one the game knows')
  end
  announce(source, 'removed the objects of mods this server does not run')
  tell(source, removed .. (removed == 1 and ' unknown object' or ' unknown objects') .. ' removed')
  if failed then refused(source, 'The rest of the cleanup', failed) end
end

-- A prison brought in from somewhere else, down to what was built: nobody in
-- it, and nothing the game has no type for.
local function cleanupMap(source)
  cleanupUnknown(source)
  cleanupPeople(source)
end

local cleanups = {prisoners = cleanupPrisoners, buildings = cleanupBuildings, people = cleanupPeople,
                  unknown = cleanupUnknown, map = cleanupMap}

-- One cleanup at a time: two of them together would send the server more
-- than it takes from the game that runs the prison.
local cleaning = false

prisonmp.registerCommand('cleanup', function(source, args)
  local what = args[1]
  if what == 'all' then return tell(source, 'Use /world reset to start the prison over') end
  if not cleanups[what] then
    return tell(source, 'Use /cleanup prisoners, people, unknown, map or buildings')
  end
  prisonmp.thread(function()
    if cleaning then return tell(source, 'A cleanup is running already') end
    cleaning = true
    local ok, why = pcall(cleanups[what], source)
    cleaning = false
    if not ok then error(why, 0) end
  end)
end, true, 'prisoners or people leave; unknown: objects of missing mods go; map: both; buildings: everything built goes')

-- /auto wire and /auto water: cables and pipes to everything that wants
-- them, a few hundred cells at a time.
local AUTO_PAUSE_MS = 500
local AUTO_ROUNDS = 600
local laying = false

local utilities = {
  wire = {lay = function() return prisonmp.autoWire() end, cells = 'cables', source = 'power station',
          uses = 'uses power'},
  water = {lay = function() return prisonmp.autoWater() end, cells = 'pipes', source = 'water pump station',
           uses = 'uses water'},
}

local function autoUtility(source, kind)
  local total, sources, wanted, unreached = 0, 0, 0, 0
  for round = 1, AUTO_ROUNDS do
    local ok, placed, left, s, w, u, off = kind.lay()
    if not ok then return refused(source, 'Laying ' .. kind.cells, placed) end
    if off and off > 0 then
      return tell(source, off .. ' of ' .. s .. ' power stations are off or overloaded. Switch them on, or add capacitors, and try again')
    end
    total, sources, wanted, unreached = total + placed, s, w, u
    if left == 0 then break end
    if round == 1 then tell(source, 'Laying ' .. kind.cells .. '. A big prison takes a while') end
    prisonmp.wait(AUTO_PAUSE_MS)
  end
  if sources == 0 then return tell(source, 'Build a ' .. kind.source .. ' first') end
  local missed = unreached > 0 and ('. ' .. unreached .. ' could not be reached') or ''
  if total == 0 then
    return tell(source, 'Everything that ' .. kind.uses .. ' has it already' .. missed)
  end
  announce(source, 'laid ' .. kind.cells .. ' to everything that ' .. kind.uses)
  tell(source, total .. ' cells of ' .. kind.cells .. ' laid' .. missed)
end

prisonmp.registerCommand('auto', function(source, args)
  local kind = utilities[args[1] or '']
  if not kind then return tell(source, 'Use /auto wire or /auto water') end
  prisonmp.thread(function()
    if laying then return tell(source, 'An /auto is running already') end
    laying = true
    local ok, why = pcall(autoUtility, source, kind)
    laying = false
    if not ok then error(why, 0) end
  end)
end, true, 'wire: cables to everything that uses power; water: pipes to everything that uses water')

prisonmp.registerCommand('time', function(source, args)
  local hour, minute = (args[1] or ''):match('^(%d%d?):?(%d?%d?)$')
  hour, minute = tonumber(hour), minute == '' and 0 or tonumber(minute)
  if not hour or not minute or hour > 23 or minute > 59 then return tell(source, 'Use /time HH or /time HH:MM') end
  prisonmp.thread(function()
    local ok, why = prisonmp.setTimeOfDay(hour, minute)
    if not ok then return refused(source, 'The clock', why) end
    announce(source, string.format('ran the clock ahead to %02d:%02d', hour, minute))
    tell(source, string.format('The clock runs ahead to %02d:%02d', hour, minute))
  end)
end, true, 'run the clock ahead, such as /time 8 or /time 21:30')
