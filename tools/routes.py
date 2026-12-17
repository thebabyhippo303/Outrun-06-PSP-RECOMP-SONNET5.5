"""Small controller-input tables for OutRun 2006: Coast 2 Coast, measured in display fields.

These are scripted button presses for headless smoke runs (``--route``). The press fields are
placeholders for skipping the logo and movie screens: they have not been tuned against a
particular boot and nothing beyond the title screen is verified.
"""

# Press START now and then so the notices, logos and the title screen advance.
TITLE = ["600-610:START", "1200-1210:START", "1800-1810:START", "2400-2410:START"]


def advance(start, end, step, buttons="CROSS"):
    """Tap one button every `step` fields from `start` through `end`."""
    return [f"{i}-{i+9}:{buttons}" for i in range(start, end + 1, step)]


# Title, then confirm through the first prompts. Unverified beyond the save prompt.
MENU = TITLE + advance(3000, 4200, 200)


def until(route, stop):
    events = []
    for event in route:
        interval, buttons = event.split(":")
        start, end = map(int, interval.split("-"))
        if start < stop:
            events.append(f"{start}-{min(stop-1, end)}:{buttons}")
    # Reserve the final field even if the last action ended early.
    events.append(f"{stop-1}:0x0")
    return ";".join(events)
