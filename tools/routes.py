"""Wonder Adventure Chapter 1 controller inputs, measured in display fields."""

TITLE = ["150-160:CIRCLE", "1450-1460:START"]
NEW = TITLE + ["1600-1610:UP", "1730-1740:CIRCLE", "1930-1940:CIRCLE",
               "2190-2200:LEFT", "2300-2315:CIRCLE"]
CONTINUE = TITLE + ["1700-1710:CIRCLE", "2050-2060:CIRCLE", "2300-2310:CIRCLE"]


def advance(start, end, step):
    return [f"{i}-{i+9}:CIRCLE" for i in range(start, end + 1, step)]


FOREST = NEW + advance(2510, 3440, 155) + [
    "3525-3540:LEFT", "3640-3655:CIRCLE"
] + advance(3890, 6930, 150) + [
    # Approach the low ledge, then jump up both steps.
    "7070-7075:NORTH+WEST", "7076-7368:NORTH", "7126-7137:CROSS",
    "7208-7220:CROSS", "7298-7310:CROSS", "7378-7390:CIRCLE",
    "7500-7511:CIRCLE", "7590-7745:NORTH", "7820-7832:CIRCLE",
    "7970-7982:CIRCLE", "8120-8130:CIRCLE",
    # Align the camera with the ravine, dash, jump and reach the rod tutorial.
    "8180-8204:EAST", "8205-8230:NORTH", "8231-8330:NORTH+R",
    "8251-8262:CROSS", "8360-8370:CIRCLE", "8480-8490:CIRCLE",
    "8580-8590:CIRCLE", "8650-8850:NORTH", "8855-8865:CIRCLE", "8980-8990:CIRCLE",
]


ROPE = FOREST + [
    "9110-9119:CIRCLE", "9220-9229:CIRCLE", "9320-9438:NORTH",
    "9439-9465:NORTH+WEST", "9466-9490:NORTH", "9504-9528:WEST",
    # Equip, enter aim, sweep right and up, then cast when the ring turns pink.
    "9575-9585:DOWN", "9655-9668:TRIANGLE", "9710-9767:EAST",
    "9768-9797:NORTH", "9840-9854:TRIANGLE", "9990-10005:CIRCLE",
    "10120-10135:CIRCLE", "10230-10245:CIRCLE",
] + advance(10400, 10950, 108) + [
    # Jump from the rope with forward momentum to land on the far ledge.
    "10980-11172:NORTH", "11040-11053:CROSS", "11195-11210:CIRCLE",
]


SWITCH = ROPE + [
    "11290-11335:WEST", "11340-11530:NORTH", "11430-11441:CIRCLE",
    "11570-11579:CIRCLE", "11680-11694:CIRCLE", "11800-11812:CIRCLE",
    "11925-11936:CIRCLE", "12040-12054:CIRCLE", "12120-12137:WEST",
    "12138-12159:NORTH+WEST", "12210-12230:NORTH+EAST",
    "12320-12330:CIRCLE", "12430-12442:CIRCLE", "12560-12572:CIRCLE",
    "12670-12684:CIRCLE", "12800-12815:CIRCLE", "12910-12921:CIRCLE",
    "13040-13054:CIRCLE", "13160-13174:CIRCLE",
]


# Take over between game actions. No save state or game executable is included.
LESSONS = [
    ("Forest path", 6900, "Move with I J K L and jump with Space."),
    ("Running jump", 8150, "Turn right, then hold E and jump as you approach the edge."),
    ("Fishing rod", 9570, "Equip with Down, press S and aim up and right. Cast with S when the ring turns pink."),
    ("Pressure plate", 12090, "Stand on the floor switch to lower the barrier."),
    ("Beyond the barrier", 12840, "Cross the ravine and climb up the other side."),
]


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
