-- warden_tablet server: relays a tablet radio line to every game.

prisonmp.on('warden_tablet:radio', function(source, text)
  if type(text) ~= 'string' or text == '' then return end
  local from = prisonmp.getPlayerName(source) or ('Player ' .. tostring(source))
  prisonmp.triggerClient('warden_tablet:radio', -1, from, text:sub(1, 120))
end)
