-- quiet_shift client: the shift panel, a locate button and F7 for the same.

local function get(key, default)
  local value = prisonmp.getGlobalState(key)
  if value == nil then return default end
  return value
end

local function show()
  prisonmp.uiPanel('shift', {
    title = 'Quiet Shift',
    anchor = 'top-right', x = 20, y = 330, width = 460,
    lines = {
      'Score: ' .. get('qs.score', 0),
      'Today: ' .. get('qs.today', 0) .. ' incidents (' .. string.format('%+d', get('qs.day_points', 0)) .. ')',
      'Quiet hours: ' .. get('qs.quiet', 0),
      'Last: ' .. get('qs.last', 'none yet'),
    },
    buttons = { {id = 'locate', label = 'Locate last incident (F7)'} },
    event = 'quiet_shift:ui',
  })
end

prisonmp.on('resource_start', show)

prisonmp.on('state_changed', function(bag, key)
  if bag == 0 and key:sub(1, 3) == 'qs.' then show() end
end)

prisonmp.on('quiet_shift:ui', function(panel, button)
  if button == 'locate' then prisonmp.triggerServer('quiet_shift:locate') end
end)

prisonmp.registerCommand('locate', function()
  prisonmp.triggerServer('quiet_shift:locate')
end, false, 'look at the last incident (F7)')
prisonmp.bindKey('F7', 'locate')

prisonmp.on('quiet_shift:goto', function(x, y, prisoner, when)
  prisonmp.setCamera(x, y)
  prisonmp.notify(string.format('Prisoner %d at %.0f, %.0f (%s)', prisoner, x, y, when), 6)
end)

prisonmp.on('quiet_shift:notice', function(text)
  prisonmp.notify(text, 8)
end)
