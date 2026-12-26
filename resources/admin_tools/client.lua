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
