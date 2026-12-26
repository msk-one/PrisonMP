-- admin_tools: chat commands for the players you trust with them.
--   /money              the prison's balance
--   /money AMOUNT       set it; +AMOUNT and -AMOUNT add and take
--   /research           what is researched and what is left
--   /research NAME      finish one item, and whatever it requires
--   /research all       finish everything
-- Every command is restricted: a player needs command.money or
-- command.research (add_ace in server.conf). The console may use them too.
-- Only the one who typed a command sees its answer. The text at the end of
-- each registerCommand is what /help shows to players who may use it.

local MAX_MONEY = 100000000

local function tell(source, text)
  if source == 0 then
    prisonmp.log(text)
  else
    prisonmp.triggerClient('admin_tools:notice', source, text:sub(1, 200))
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
      tell(source, 'Researched ' .. #finished .. ' items')
    else
      tell(source, 'Researched ' .. table.concat(finished, ', '))
    end
  end)
end, true, 'show the research; NAME finishes one item, all finishes everything')
