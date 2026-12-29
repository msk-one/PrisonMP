-- admin_tools client: shows an answer to the player who typed the command.

prisonmp.on('admin_tools:notice', function(text)
  prisonmp.notify(text, 8)
end)

prisonmp.on('admin_tools:research', function(lines)
  prisonmp.uiPanel('research', {
    title = 'Research',
    anchor = 'left', x = 20, y = 0, width = 760,
    lines = lines,
    buttons = { { id = 'close', label = 'Close' } },
    event = 'admin_tools:ui',
  })
end)

prisonmp.on('admin_tools:ui', function()
  prisonmp.uiRemove('research')
end)

-- /build as a button, for the players the server says may use it.
prisonmp.on('admin_tools:build_button', function()
  prisonmp.uiPanel('build', {
    anchor = 'bottom-right', x = 20, y = 150, width = 150,
    buttons = { { id = 'build', label = 'Build now' } },
    event = 'admin_tools:build_click',
  })
end)

prisonmp.on('admin_tools:build_click', function()
  prisonmp.triggerServer('admin_tools:build_now')
end)

-- The server asks where this player points or looks, for /spawn, /remove and
-- /goto. Outside the prison there is no place to tell.
prisonmp.on('admin_tools:where', function(what)
  local place = what == 'mouse' and prisonmp.getCursor() or what == 'camera' and prisonmp.getCamera() or nil
  prisonmp.triggerServer('admin_tools:here', what, place and place.x, place and place.y)
end)

prisonmp.on('admin_tools:look', function(x, y)
  prisonmp.setCamera(x, y)
end)
