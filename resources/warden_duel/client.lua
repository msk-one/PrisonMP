-- warden_duel client: the duel panel, and F8 to jump to the last incident in
-- your half.

local lastX, lastY = nil, nil

local function side(key)
  local value = prisonmp.getGlobalState('wd.' .. key)
  if type(value) ~= 'string' then return '?', 'open', 0, 0 end
  local name, player, day, wins = value:match('^([^|]*)|([^|]*)|(-?%d+)|(%d+)$')
  return name or '?', player or 'open', tonumber(day) or 0, tonumber(wins) or 0
end

local function show()
  local mine = prisonmp.getPlayerState(prisonmp.getLocalActor(), 'wd.side') or 'spectator'
  local lines = { 'You: ' .. mine }
  for _, key in ipairs({ 'west', 'east' }) do
    local name, player, day, wins = side(key)
    lines[#lines + 1] = string.format('%s, %s: %+d today, %d won', name, player, day, wins)
  end
  local winner = prisonmp.getGlobalState('wd.winner')
  if winner and winner ~= '' then lines[#lines + 1] = winner .. ' warden wins the match' end
  lines[#lines + 1] = 'Split at x ' .. tostring(prisonmp.getGlobalState('wd.split') or '?')
  prisonmp.uiPanel('duel', {
    title = 'Warden Duel',
    anchor = 'top-right', x = 20, y = 520, width = 520,
    lines = lines,
    buttons = { { id = 'last', label = 'My last incident (F8)' } },
    event = 'warden_duel:ui',
  })
end

local function jump()
  if lastX then
    prisonmp.setCamera(lastX, lastY)
  else
    prisonmp.notify('No incident in your half yet', 5)
  end
end

prisonmp.on('resource_start', show)
prisonmp.on('state_changed', function(bag, key)
  if key:sub(1, 3) == 'wd.' then show() end
end)
prisonmp.on('warden_duel:ui', function(panel, button)
  if button == 'last' then jump() end
end)
prisonmp.registerCommand('lastincident', jump, false, 'look at the last incident in your half (F8)')
prisonmp.bindKey('F8', 'lastincident')
prisonmp.on('warden_duel:last', function(x, y) lastX, lastY = x, y end)
prisonmp.on('warden_duel:notice', function(text) prisonmp.notify(text, 8) end)
