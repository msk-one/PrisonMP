"""Run python tools/gen_luals.py PATH_TO_SERVER to refresh the LuaLS library."""

import argparse
import json
from pathlib import Path
import re
import subprocess
import tempfile


ROOT = Path(__file__).resolve().parents[1]
OUTPUT = ROOT / "resources/resource-kit/editor/prisonmp.lua"
PRELUDE = """---@meta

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
"""

HELP = {
    "log": ("", "Write a line to this side's log."),
    "on": ("", "Listen for a built-in event or a resource:event. Client events arrive on the server with the sender first."),
    "getConfig": ("boolean|integer|string", "Read a setting declared in resource.conf."),
    "emit": ("", "Send a single scalar to every player."),
    "setGameSpeed": ("boolean", "Set the speed for the whole prison: 0 (paused), 1, 2 or 3."),
    "getGameSpeed": ("integer", "Read the prison's speed: 0 (paused), 1, 2 or 3."),
    "triggerClient": ("boolean", "Send to one ready actor, or -1 for everyone ready."),
    "triggerServer": ("boolean", "Send this resource's event to the server."),
    "trigger": ("", "Dispatch to running resources on this side after the handler returns."),
    "setGlobalState": ("boolean", "Sync a key to all games. Pass nil to delete it."),
    "getGlobalState": ("PrisonValue", "Read a shared key from bag 0."),
    "setPlayerState": ("boolean", "Sync a ready player's key until they leave. Pass nil to delete it."),
    "getPlayerState": ("PrisonValue", "Read a player's synced key."),
    "setObjectState": ("boolean", "Sync a key by object id. Pass nil to delete it."),
    "getObjectState": ("PrisonValue", "Read a synced key by object id."),
    "getPlayers": ("integer[]", "List ready actors."),
    "getPlayerName": ("string?", "Look up an actor's name."),
    "getPlayerIdentifiers": ("string[]", "List a player's identifiers. Only license is proven."),
    "isAllowed": ("boolean", "Check an access rule such as command.kick. Actor 0 is the console."),
    "kickPlayer": ("boolean", "Disconnect an actor with a reason."),
    "banPlayer": ("boolean", "Ban the actor's identifiers and disconnect them."),
    "setMenuName": ("boolean", "Set the name on the server menu. nil brings back the one from server.conf."),
    "setMenuMessage": ("boolean", "Set the owner's message on the server menu. nil brings back the one from server.conf."),
    "worldInfo": ("string|integer|nil", "Read source, sha256, bytes, directories, contentMask or checkpoints."),
    "worldValue": ("PrisonValue", "Read the last checkpoint by dotted path, e.g. Finance.Balance."),
    "worldCount": ("integer?", "Count entries at a dotted path in the last checkpoint."),
    "checkpoint": ("boolean", "Request a checkpoint. Listen for checkpoint_saved."),
    "reloadPlayers": ("boolean", "Make every player other than the one whose game runs the prison load the prison again in place, after a change too big to pass on piece by piece. False without such a game."),
    "setTimeout": ("integer", "Run once after a delay in milliseconds. Returns a timer id."),
    "setInterval": ("integer", "Repeat every ms (at least 10). Returns a timer id."),
    "clearTimer": ("boolean", "Cancel a timer by id."),
    "thread": ("integer", "Start a coroutine that can wait for time or answers."),
    "wait": ("", "Yield a thread for this many milliseconds."),
    "now": ("integer", "Read the clock in milliseconds."),
    "registerCommand": ("", "Server: handler(source, args, raw), source 0 for console. Restricted needs command.<name>. Client: handler(args, raw). The description is one line for /help."),
    "export": ("", "Offer a function to other resources on this side."),
    "callExport": ("any", "Call an export on this side. Returns the function's results."),
    "setKvp": ("", "Store a value across restarts. Pass nil to delete it."),
    "getKvp": ("PrisonValue", "Read this resource's saved value, or nil."),
    "deleteKvp": ("boolean", "Delete a saved key. Returns whether it existed."),
    "getKvpKeys": ("string[]", "List saved keys in order, optionally filtered by prefix."),
    "getLocalActor": ("integer?", "Get the actor of this game."),
    "getCamera": ("{x: number, y: number, zoom: number}?", "Read the camera in cells, or nil without a world."),
    "getCursor": ("{x: number, y: number}?", "Read the cursor in cells, or nil without a world."),
    "setCamera": ("boolean", "Move the local camera to a cell."),
    "bindKey": ("boolean", "Run a command on F1-F12, A-Z or 0-9."),
    "sendNuiMessage": ("boolean", "Send a table to the page as a window message."),
    "setNuiFocus": ("boolean", "Give or return keyboard and mouse focus. Cursor defaults to focus."),
    "registerNuiCallback": ("", "Handle a POST to https://<resource>/<name>. Call cb with the reply."),
    "uiPanel": ("boolean", "Show or replace a native panel by id."),
    "uiRemove": ("boolean", "Remove a native panel by id."),
    "notify": ("boolean", "Show a notice for 5 seconds by default, at most 30."),
}

ANSWERS = {
    "gameEval": "Run read-only code in this game.",
    "simulatorEval": "Run code on the simulator.",
    "spawnObject": "Spawn an object and get its id.",
    "deleteObject": "Delete an object by id.",
    "getObject": "Get the object's type, x and y.",
    "getObjectProperty": "Read one property by name.",
    "setObjectProperty": "Set one property by name.",
    "getObjectPosition": "Get the object's x and y.",
    "moveObject": "Place an object at x, y.",
    "navigateObject": "Ask an object to walk to x, y.",
    "findObjects": "List nearby object ids of a type.",
    "getCell": "Read Mat, Con and Ind at a cell.",
    "setCellMaterial": "Change a cell's material.",
    "getMoney": "Read the prison's balance.",
    "setMoney": "Set the prison's balance.",
    "getGameTime": "Read game time in minutes.",
    "getResearch": "List research items, their progress and prerequisites.",
    "completeResearch": "Permanently finish an item and its prerequisites. Lists the names just finished.",
    "completeAllResearch": "Permanently finish all research. Lists the names just finished.",
    "findObjectsAt": "List the objects near a point as {id, type, person}, nearest first.",
    "setTimeOfDay": "Run the clock ahead to the next time it shows this hour and minute.",
    "setLockdown": "Start a lockdown in every sector, or end it.",
    "calmRiot": "Make every rioting prisoner give up. Gets how many did.",
    "startRiot": "Make prisoners start a riot at once: this many, or everyone for 0. Gets how many did.",
    "finishBuilding": "Finish everything that waits to be built, installed or dismantled. Gets how many jobs.",
    "removePrisoners": "Take prisoners out of the prison, up to 300 a call. Gets how many, and true when there are more: wait half a second and call again.",
    "removeObjects": "Remove objects that are not a person, an animal, a vehicle or a tree, up to 300 a call. Gets how many, and true when there are more: wait half a second and call again.",
    "autoWire": "Lay cables from the nearest power station to everything that uses power, each station with an area of its own, up to 300 cells a call. Gets the cells laid, the cells still to lay (wait half a second and call again), the power stations, the objects that use power and how many of those could not be reached.",
    "autoWater": "Lay pipes from the water pump stations to everything that uses water, large pipe as the trunk and small pipe for the last cells, up to 300 cells a call. Gets the cells laid, the cells still to lay, the pumps, the objects that use water and how many of those could not be reached.",
    "removePeople": "Take everyone out of the prison: prisoners, staff, visitors and dogs, up to 300 a call. Gets how many, and true when there are more: wait half a second and call again.",
    "removeUnknownObjects": "Remove the objects the game has no type for, such as those of mods the server does not run, up to 300 a call. Gets how many, and true when there are more.",
    "cancelDeliveries": "Call off what was ordered for building and is no longer needed: the concrete, bricks and steel on the prison's order and the stacks of them still on a truck, and for each object finishBuilding put in place the one ordered for it, on the order, on a truck or in its box. Up to 300 a call. Gets how many stacks and boxes went, true when there are more, and how much came off the order.",
    "clearGround": "Turn the built cells of a box of up to 900 cells into dirt under the open sky; ground, water and roads stay. Gets how many changed.",
    "getWorldSize": "Gets the prison's width and height in cells.",
}

TYPES = {
    "value": "PrisonValue",
    "string|nil": "string?",
    "function(source, args, raw)": "fun(source: integer, args: string[], raw: string)",
    "function(args, raw)": "fun(args: string[], raw: string)",
    "function(data, cb)": "fun(data: table, cb: fun(reply?: table))",
}


def params(arguments):
    for arg in re.split(r", (?![^()]*\))", arguments) if arguments else []:
        if arg in ("answer?", "answer: string|function|nil"):
            yield "answer?", "PrisonAnswer"
            continue
        name, kind = arg.split(": ")
        if kind.endswith("?"):
            name += "?"
            kind = kind[:-1]
        yield name, "PrisonPanel" if name == "spec" else TYPES.get(kind, kind)


def signature(arguments):
    return ", ".join(f"{name}: {kind}" for name, kind in params(arguments))


def generate(contract):
    functions = {}
    events = {}
    for line in contract.splitlines():
        if not line.startswith("--@api "):
            continue
        side, kind, name, args, permission = re.fullmatch(
            r"--@api side=(\w+) kind=(\w+) name=(\S+) args=\((.*)\) permission=(\S+)", line
        ).groups()
        if kind == "event":
            events[name] = signature(args)
        else:
            functions.setdefault(name.removeprefix("prisonmp."), {})[side] = (args, permission)
    if set(functions) != HELP.keys() | ANSWERS.keys() or not events:
        raise ValueError(f"Check hover text against the server: {set(functions) ^ (HELP.keys() | ANSWERS.keys())}")

    lines = [PRELUDE]
    for name, sides in functions.items():
        args, permission = next(iter(sides.values()))
        if name in ANSWERS:
            returns = "boolean, ..."
            note = ANSWERS[name] + " Pass an event or callback, or omit inside a thread for ok and results."
        else:
            returns, note = HELP[name]
        if permission != "none":
            note += f" Needs {permission}."
        lines.append(f"---{' + '.join(sides).capitalize()}. {note}")
        if name == "on":
            for event, handler in events.items():
                lines.append(f"---@overload fun(event: '{event}', handler: fun({handler}))")
        for alternate, _ in list(sides.values())[1:]:
            if alternate != args:
                lines.append(f"---@overload fun({signature(alternate)})")
        names = []
        for key, kind in params(args):
            lines.append(f"---@param {key} {kind}")
            names.append(key.rstrip("?"))
        if returns:
            lines.append(f"---@return {returns}")
        lines.extend([f"function prisonmp.{name}({', '.join(names)}) end", ""])
    return "\n".join(lines)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("server", type=Path)
    parser.add_argument("--check", action="store_true")
    args = parser.parse_args()
    with tempfile.TemporaryDirectory() as folder:
        subprocess.run([args.server.resolve(), "--write-contract", "api.json"], cwd=folder, check=True)
        contract = json.loads((Path(folder) / "api.json").read_text(encoding="utf-8"))["luaContract"]
    text = generate(contract)
    if args.check:
        if not OUTPUT.exists() or OUTPUT.read_text(encoding="utf-8") != text:
            raise SystemExit("Lua definitions out of date. Run python tools/gen_luals.py PATH_TO_SERVER")
    else:
        OUTPUT.parent.mkdir(exist_ok=True)
        OUTPUT.write_bytes(text.encode())


if __name__ == "__main__":
    main()
