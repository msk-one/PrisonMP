-- empty_shell client: the welcome notice and the rules panel.

prisonmp.on('empty_shell:welcome', function(text)
  prisonmp.notify(text, 10)
end)

prisonmp.on('empty_shell:rules', function(lines)
  prisonmp.uiPanel('rules', {
    title = 'House rules',
    anchor = 'left', x = 20, y = 0, width = 620,
    lines = lines,
    buttons = { { id = 'close', label = 'Close' } },
    event = 'empty_shell:ui',
  })
end)

prisonmp.on('empty_shell:ui', function()
  prisonmp.uiRemove('rules')
end)
