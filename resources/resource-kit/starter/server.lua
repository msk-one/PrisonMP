local greeting = 'Hello from starter!'

local function greet(actor)
  if actor == 0 then
    prisonmp.log(greeting)
  else
    prisonmp.triggerClient('starter:greet', actor, greeting)
  end
end

prisonmp.on('player_ready', greet)
prisonmp.registerCommand('hi_starter', greet, false, 'say hello')
