-- hello client: a notice for each greeting, a panel with the visit count,
-- and F9 (or /wave) to wave at everyone.

local function show()
  prisonmp.uiPanel('hello', {
    title = 'Hello',
    anchor = 'left', x = 20, y = 0, width = 300,
    lines = { 'Visits: ' .. (prisonmp.getGlobalState('hello.visits') or 0) },
  })
end

prisonmp.on('resource_start', show)

prisonmp.on('state_changed', function(bag, key)
  if bag == 0 and key == 'hello.visits' then show() end
end)

prisonmp.on('hello:greet', function(text)
  prisonmp.notify(text, 6)
end)

prisonmp.registerCommand('wave', function()
  prisonmp.triggerServer('hello:wave')
end, false, 'wave to everyone (F9)')
prisonmp.bindKey('F9', 'wave')
