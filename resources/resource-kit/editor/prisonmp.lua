---@meta

---@alias PrisonValue boolean|number|string|table|nil
---@alias PrisonAnswer string|fun(ok: boolean, ...: PrisonValue)

---@class PrisonPanel
---@field title? string
---@field lines? string[]
---@field buttons? {id: string, label: string}[]
---@field anchor? string
---@field x? number
---@field y? number
---@field width? number
---@field event? string

---Synced state. Only server scripts can write state bags.
---@type table<string, PrisonValue>
GlobalState = {}

---@param actor integer
---@return {state: table<string, PrisonValue>}
function Player(actor) end

---@param object integer
---@return {state: table<string, PrisonValue>}
function Entity(object) end

---@type table<string, table<string, function>>
exports = {}

prisonmp = {}

---Server + client. Write a line to this side's log.
---@param message string
function prisonmp.log(message) end

---Server + client. Listen for a built-in event or a resource:event. Client events arrive on the server with the sender first.
---@overload fun(event: 'resource_start', handler: fun())
---@overload fun(event: 'resource_stop', handler: fun())
---@overload fun(event: 'player_ready', handler: fun(actor: integer))
---@overload fun(event: 'player_left', handler: fun(actor: integer))
---@overload fun(event: 'simulator_elected', handler: fun(actor: integer))
---@overload fun(event: 'simulator_left', handler: fun(actor: integer))
---@overload fun(event: 'checkpoint_saved', handler: fun(trigger: string))
---@overload fun(event: 'chat_message', handler: fun(actor: integer, text: string))
---@overload fun(event: 'day_changed', handler: fun(day: integer))
---@overload fun(event: 'hour_changed', handler: fun(day: integer, hour: integer))
---@overload fun(event: 'misconduct', handler: fun(prisoner: integer, type: string, quantity: number, x: number, y: number))
---@overload fun(event: 'deaths_changed', handler: fun(total: integer))
---@overload fun(event: 'lockdown_changed', handler: fun(active: boolean))
---@overload fun(event: 'weapons_free_changed', handler: fun(active: boolean))
---@overload fun(event: 'bangup_changed', handler: fun(active: boolean))
---@overload fun(event: 'riot_changed', handler: fun(active: boolean, prisoners: integer))
---@overload fun(event: 'prisoner_died', handler: fun(prisoner: integer, x: number, y: number))
---@overload fun(event: 'staff_died', handler: fun(staff: integer, x: number, y: number))
---@overload fun(event: 'prisoner_released', handler: fun(prisoner: integer, x: number, y: number))
---@overload fun(event: 'prisoner_escaped', handler: fun(prisoner: integer, x: number, y: number))
---@overload fun(event: 'state_changed', handler: fun(bag: integer, key: string, value: PrisonValue))
---@overload fun(event: 'object_state_changed', handler: fun(object: integer, key: string, value: PrisonValue))
---@param event string
---@param handler function
function prisonmp.on(event, handler) end

---Server. Read a setting declared in resource.conf.
---@param key string
---@return boolean|integer|string
function prisonmp.getConfig(key) end

---Server. Send a single scalar to every player.
---@param event string
---@param value boolean|integer|string
function prisonmp.emit(event, value) end

---Server. Set the speed for the whole prison: 0 (paused), 1, 2 or 3. Needs game.speed.
---@param speed integer
---@return boolean
function prisonmp.setGameSpeed(speed) end

---Server. Read the prison's speed: 0 (paused), 1, 2 or 3.
---@return integer
function prisonmp.getGameSpeed() end

---Server. Send to one ready actor, or -1 for everyone ready.
---@param event string
---@param target integer
---@param ... PrisonValue
---@return boolean
function prisonmp.triggerClient(event, target, ...) end

---Server + client. Dispatch to running resources on this side after the handler returns.
---@param event string
---@param ... PrisonValue
function prisonmp.trigger(event, ...) end

---Server. Sync a key to all games. Pass nil to delete it.
---@param key string
---@param value PrisonValue
---@return boolean
function prisonmp.setGlobalState(key, value) end

---Server. Sync a key by object id. Pass nil to delete it.
---@param object integer
---@param key string
---@param value PrisonValue
---@return boolean
function prisonmp.setObjectState(object, key, value) end

---Server + client. Read a synced key by object id.
---@param object integer
---@param key string
---@return PrisonValue
function prisonmp.getObjectState(object, key) end

---Server + client. Read a shared key from bag 0.
---@param key string
---@return PrisonValue
function prisonmp.getGlobalState(key) end

---Server. Sync a ready player's key until they leave. Pass nil to delete it.
---@param actor integer
---@param key string
---@param value PrisonValue
---@return boolean
function prisonmp.setPlayerState(actor, key, value) end

---Server + client. Read a player's synced key.
---@param actor integer
---@param key string
---@return PrisonValue
function prisonmp.getPlayerState(actor, key) end

---Server. List ready actors.
---@return integer[]
function prisonmp.getPlayers() end

---Server. Look up an actor's name.
---@param actor integer
---@return string?
function prisonmp.getPlayerName(actor) end

---Server. List a player's identifiers. Only license is proven.
---@param actor integer
---@return string[]
function prisonmp.getPlayerIdentifiers(actor) end

---Server. Check an access rule such as command.kick. Actor 0 is the console.
---@param actor integer
---@param object string
---@return boolean
function prisonmp.isAllowed(actor, object) end

---Server. Disconnect an actor with a reason. Needs players.admin.
---@param actor integer
---@param reason string
---@return boolean
function prisonmp.kickPlayer(actor, reason) end

---Server. Ban the actor's identifiers and disconnect them. Needs players.admin.
---@param actor integer
---@param reason string
---@return boolean
function prisonmp.banPlayer(actor, reason) end

---Server. Set the name on the server menu. nil brings back the one from server.conf.
---@param name string?
---@return boolean
function prisonmp.setMenuName(name) end

---Server. Set the owner's message on the server menu. nil brings back the one from server.conf.
---@param message string?
---@return boolean
function prisonmp.setMenuMessage(message) end

---Server. Read source, sha256, bytes, directories, contentMask or checkpoints.
---@param key string
---@return string|integer|nil
function prisonmp.worldInfo(key) end

---Server. Read the last checkpoint by dotted path, e.g. Finance.Balance.
---@param path string
---@return PrisonValue
function prisonmp.worldValue(path) end

---Server. Count entries at a dotted path in the last checkpoint.
---@param path string
---@return integer?
function prisonmp.worldCount(path) end

---Server. Request a checkpoint. Listen for checkpoint_saved. Needs world.checkpoint.
---@return boolean
function prisonmp.checkpoint() end

---Server. Run code on the simulator. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param source string
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.simulatorEval(source, answer) end

---Server + client. Run once after a delay in milliseconds. Returns a timer id.
---@param ms integer
---@param fn function
---@return integer
function prisonmp.setTimeout(ms, fn) end

---Server + client. Repeat every ms (at least 10). Returns a timer id.
---@param ms integer
---@param fn function
---@return integer
function prisonmp.setInterval(ms, fn) end

---Server + client. Cancel a timer by id.
---@param id integer
---@return boolean
function prisonmp.clearTimer(id) end

---Server + client. Start a coroutine that can wait for time or answers.
---@param fn function
---@return integer
function prisonmp.thread(fn) end

---Server + client. Yield a thread for this many milliseconds.
---@param ms? integer
function prisonmp.wait(ms) end

---Server + client. Read the clock in milliseconds.
---@return integer
function prisonmp.now() end

---Server + client. Server: handler(source, args, raw), source 0 for console. Restricted needs command.<name>. Client: handler(args, raw). The description is one line for /help.
---@overload fun(name: string, handler: fun(args: string[], raw: string), restricted?: false, description?: string)
---@param name string
---@param handler fun(source: integer, args: string[], raw: string)
---@param restricted? boolean
---@param description? string
function prisonmp.registerCommand(name, handler, restricted, description) end

---Server. Spawn an object and get its id. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param type string
---@param x number
---@param y number
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.spawnObject(type, x, y, answer) end

---Server. Delete an object by id. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.deleteObject(id, answer) end

---Server. Get the object's type, x and y. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getObject(id, answer) end

---Server. Read one property by name. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param name string
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getObjectProperty(id, name, answer) end

---Server. Get the object's x and y. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getObjectPosition(id, answer) end

---Server. Set one property by name. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param name string
---@param value boolean|number|string
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.setObjectProperty(id, name, value, answer) end

---Server. Place an object at x, y. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param x number
---@param y number
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.moveObject(id, x, y, answer) end

---Server. Ask an object to walk to x, y. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param x number
---@param y number
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.navigateObject(id, x, y, answer) end

---Server. List nearby object ids of a type. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param id integer
---@param type string
---@param radius number
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.findObjects(id, type, radius, answer) end

---Server. Read Mat, Con and Ind at a cell. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param x integer
---@param y integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getCell(x, y, answer) end

---Server. Change a cell's material. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param x integer
---@param y integer
---@param material string
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.setCellMaterial(x, y, material, answer) end

---Server. Read the prison's balance. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getMoney(answer) end

---Server. Set the prison's balance. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param amount number
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.setMoney(amount, answer) end

---Server. Read game time in minutes. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getGameTime(answer) end

---Server. List research items, their progress and prerequisites. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getResearch(answer) end

---Server. Permanently finish an item and its prerequisites. Lists the names just finished. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param name string
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.completeResearch(name, answer) end

---Server. Permanently finish all research. Lists the names just finished. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.completeAllResearch(answer) end

---Server. List the objects near a point as {id, type, person}, nearest first. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param x number
---@param y number
---@param radius number
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.findObjectsAt(x, y, radius, answer) end

---Server. Run the clock ahead to the next time it shows this hour and minute. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param hour integer
---@param minute integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.setTimeOfDay(hour, minute, answer) end

---Server. Start a lockdown in every sector, or end it. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param on boolean
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.setLockdown(on, answer) end

---Server. Make every rioting prisoner give up. Gets how many did. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.calmRiot(answer) end

---Server. Make prisoners start a riot at once: this many, or everyone for 0. Gets how many did. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param count integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.startRiot(count, answer) end

---Server. Finish everything that waits to be built, installed or dismantled. Gets how many jobs. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.finishBuilding(answer) end

---Server. Take prisoners out of the prison, up to 300 a call. Gets how many, and true when there are more: wait half a second and call again. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.removePrisoners(answer) end

---Server. Remove objects that are not a person, an animal, a vehicle or a tree, up to 300 a call. Gets how many, and true when there are more: wait half a second and call again. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.removeObjects(answer) end

---Server. Take everyone out of the prison: prisoners, staff, visitors and dogs, up to 300 a call. Gets how many, and true when there are more: wait half a second and call again. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.removePeople(answer) end

---Server. Remove the objects the game has no type for, such as those of mods the server does not run, up to 300 a call. Gets how many, and true when there are more. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.removeUnknownObjects(answer) end

---Server. Lay cables from the nearest power station to everything that uses power, each station with an area of its own, up to 300 cells a call. Gets the cells laid, the cells still to lay (wait half a second and call again), the power stations, the objects that use power and how many of those could not be reached. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.autoWire(answer) end

---Server. Lay pipes from the water pump stations to everything that uses water, large pipe as the trunk and small pipe for the last cells, up to 300 cells a call. Gets the cells laid, the cells still to lay, the pumps, the objects that use water and how many of those could not be reached. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.autoWater(answer) end

---Server. Call off what was ordered for building and is no longer needed: the concrete, bricks and steel on the prison's order and the stacks of them still on a truck, and for each object finishBuilding put in place the one ordered for it, on the order, on a truck or in its box. Up to 300 a call. Gets how many stacks and boxes went, true when there are more, and how much came off the order. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.cancelDeliveries(answer) end

---Server. Turn the built cells of a box of up to 900 cells into dirt under the open sky; ground, water and roads stay. Gets how many changed. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param x0 integer
---@param y0 integer
---@param x1 integer
---@param y1 integer
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.clearGround(x0, y0, x1, y1, answer) end

---Server. Gets the prison's width and height in cells. Pass an event or callback, or omit inside a thread for ok and results. Needs world.edit.
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.getWorldSize(answer) end

---Server. Make every player other than the one whose game runs the prison load the prison again in place, after a change too big to pass on piece by piece. False without such a game. Needs world.edit.
---@return boolean
function prisonmp.reloadPlayers() end

---Server + client. Offer a function to other resources on this side.
---@param name string
---@param fn function
function prisonmp.export(name, fn) end

---Server + client. Call an export on this side. Returns the function's results.
---@param resource string
---@param name string
---@param ... PrisonValue
---@return any
function prisonmp.callExport(resource, name, ...) end

---Server. Store a value across restarts. Pass nil to delete it.
---@param key string
---@param value PrisonValue
function prisonmp.setKvp(key, value) end

---Server. Read this resource's saved value, or nil.
---@param key string
---@return PrisonValue
function prisonmp.getKvp(key) end

---Server. Delete a saved key. Returns whether it existed.
---@param key string
---@return boolean
function prisonmp.deleteKvp(key) end

---Server. List saved keys in order, optionally filtered by prefix.
---@param prefix? string
---@return string[]
function prisonmp.getKvpKeys(prefix) end

---Client. Send this resource's event to the server.
---@param event string
---@param ... PrisonValue
---@return boolean
function prisonmp.triggerServer(event, ...) end

---Client. Get the actor of this game.
---@return integer?
function prisonmp.getLocalActor() end

---Client. Run read-only code in this game. Pass an event or callback, or omit inside a thread for ok and results.
---@param source string
---@param answer? PrisonAnswer
---@return boolean, ...
function prisonmp.gameEval(source, answer) end

---Client. Read the camera in cells, or nil without a world.
---@return {x: number, y: number, zoom: number}?
function prisonmp.getCamera() end

---Client. Read the cursor in cells, or nil without a world.
---@return {x: number, y: number}?
function prisonmp.getCursor() end

---Client. Move the local camera to a cell.
---@param x number
---@param y number
---@return boolean
function prisonmp.setCamera(x, y) end

---Client. Run a command on F1-F12, A-Z or 0-9.
---@param key string
---@param command string
---@return boolean
function prisonmp.bindKey(key, command) end

---Client. Send a table to the page as a window message.
---@param message table
---@return boolean
function prisonmp.sendNuiMessage(message) end

---Client. Give or return keyboard and mouse focus. Cursor defaults to focus.
---@param focus boolean
---@param cursor? boolean
---@return boolean
function prisonmp.setNuiFocus(focus, cursor) end

---Client. Handle a POST to https://<resource>/<name>. Call cb with the reply.
---@param name string
---@param handler fun(data: table, cb: fun(reply?: table))
function prisonmp.registerNuiCallback(name, handler) end

---Client. Show or replace a native panel by id.
---@param id string
---@param spec PrisonPanel
---@return boolean
function prisonmp.uiPanel(id, spec) end

---Client. Remove a native panel by id.
---@param id string
---@return boolean
function prisonmp.uiRemove(id) end

---Client. Show a notice for 5 seconds by default, at most 30.
---@param text string
---@param seconds? integer
---@return boolean
function prisonmp.notify(text, seconds) end
