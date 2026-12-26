-- warden_tablet: a NUI sample. F6 (or /tablet) opens a tablet page drawn by
-- Chromium over the game. It shows where your camera is and a radio log, and
-- its Send button radios a line to every warden through the server. While it
-- is open the page has the keyboard and mouse; Escape or Close hands them
-- back to the game.

local open = false

local function refresh()
  local camera = prisonmp.getCamera()
  prisonmp.sendNuiMessage({
    type = 'state',
    actor = prisonmp.getLocalActor() or 0,
    camera = camera and { x = math.floor(camera.x), y = math.floor(camera.y) } or false,
  })
end

local function toggle()
  open = not open
  prisonmp.sendNuiMessage({ type = 'show', show = open })
  prisonmp.setNuiFocus(open, open)
  if open then refresh() end
end

prisonmp.registerCommand('tablet', toggle, false, 'open or close the tablet (F6)')
prisonmp.bindKey('F6', 'tablet')

prisonmp.registerNuiCallback('close', function(_, cb)
  if open then toggle() end
  cb({ ok = true })
end)

prisonmp.registerNuiCallback('radio', function(data, cb)
  local text = type(data.text) == 'string' and data.text:sub(1, 120) or ''
  if text == '' then
    cb({ ok = false, error = 'Nothing to send' })
    return
  end
  prisonmp.triggerServer('warden_tablet:radio', text)
  cb({ ok = true })
end)

prisonmp.on('warden_tablet:radio', function(from, text)
  prisonmp.sendNuiMessage({ type = 'radio', from = from, text = text })
  if not open then prisonmp.notify(from .. ': ' .. text, 6) end
end)
