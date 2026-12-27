-- coop_architect client: the co-op panel and its notices. /status hides and
-- shows the panel.

local shown = true

local function get(key, default)
  local value = prisonmp.getGlobalState(key)
  if value == nil or value == '' then return default end
  return value
end

local function show()
  if not shown then return end
  local lines = {
    'Day ' .. get('ca.day', 0) .. '   Deaths ' .. get('ca.deaths', 0) .. '   Escapes ' .. get('ca.escapes', 0) ..
      '   Riots ' .. get('ca.riots', 0),
    'Players: ' .. get('ca.players', 'nobody yet'),
  }
  local vote = get('ca.vote', nil)
  if vote then
    lines[#lines + 1] = 'Vote: ' .. vote
    lines[#lines + 1] = 'Type /vote yes or /vote no'
  end
  prisonmp.uiPanel('coop', {
    title = 'Co-op Architect',
    anchor = 'top-right', x = 20, y = 540, width = 520,
    lines = lines,
  })
end

prisonmp.on('resource_start', show)

prisonmp.on('state_changed', function(bag, key)
  if bag == 0 and key:sub(1, 3) == 'ca.' then show() end
end)

prisonmp.on('coop_architect:notice', function(text)
  prisonmp.notify(text, 8)
end)

prisonmp.registerCommand('status', function()
  shown = not shown
  if shown then show() else prisonmp.uiRemove('coop') end
end, false, 'show or hide the co-op panel')
