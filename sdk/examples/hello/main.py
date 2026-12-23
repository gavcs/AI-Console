"""Hello: an example AI Console plugin.

- /hello <name>  a prompt command: the app sends the prompt, the program isn't asked.
- /count         a run command: the program counts the chat's messages and shows the number.
- Greetings      a panel: a list of the greetings made in the chat, a form to greet
                 someone, and a button to clear the list. Clicking a greeting drafts it.
- settings       the greeting word, and whether to shout it.
- chat.turn_done each finished reply is counted and shown in the panel.
"""
import threading

from aiconsole_plugin import Event, PanelAction, PanelOpen, Plugin, outcome, ui

plugin = Plugin()
lock = threading.Lock()
greetings: dict[str, list[str]] = {}        # chat -> the greetings made in it
replies: dict[str, int] = {}                # chat -> replies the model finished


def greet(name: str) -> str:
    text = f"{plugin.settings.get('greeting') or 'Hello'}, {name}!"
    return text.upper() if plugin.settings.get("shout") else text


def content(chat: str) -> dict:
    """The Greetings panel for one chat."""
    with lock:
        made = list(greetings.get(chat, []))
        turns = replies.get(chat, 0)
    return ui.column(
        ui.text("Greetings", style="title"),
        ui.text(f"The model has finished {turns} repl{'y' if turns == 1 else 'ies'} in this chat.", style="subtle"),
        ui.list([ui.item(str(i), g) for i, g in enumerate(made)], action="pick") if made
        else ui.text("No greetings yet.", style="subtle"),
        ui.separator(),
        ui.form("greet", [ui.field("name", "Who to greet", default="world")], "Greet", "greet"),
        ui.button("Clear", action="clear") if made else None,
    )


@plugin.command("count")
def count(run):
    messages = plugin.chat_messages(run.chat, last=200)
    return outcome.show(f"This chat has {len(messages)} message{'s' if len(messages) != 1 else ''} "
                        f"(of the last 200).")


@plugin.panel("greetings")
def open_greetings(panel: PanelOpen):
    return content(panel.chat)


@plugin.action("greetings", "greet")
def add_greeting(action: PanelAction):
    name = str(action.form.get("name") or "world").strip() or "world"
    with lock:
        greetings.setdefault(action.chat, []).append(greet(name))
    return content(action.chat)


@plugin.action("greetings", "pick")
def pick(action: PanelAction):
    with lock:
        made = greetings.get(action.chat, [])
        text = made[int(action.value)] if str(action.value).isdigit() and int(action.value) < len(made) else ""
    if text:
        plugin.draft(action.chat, text)
    return None                                 # the panel stays as it is


@plugin.action("greetings", "clear")
def clear(action: PanelAction):
    with lock:
        greetings.pop(action.chat, None)
    return content(action.chat)


@plugin.on("chat.turn_done")
def turn_done(event: Event):
    with lock:
        replies[event.chat] = replies.get(event.chat, 0) + 1
    if ("greetings", event.chat) in plugin.open_panels:
        plugin.update_panel("greetings", content(event.chat), chat=event.chat)


@plugin.on_settings
def settings_changed(settings: dict):
    print(f"settings changed: greeting {settings.get('greeting')!r}")    # goes to the plugin's log


plugin.run()
