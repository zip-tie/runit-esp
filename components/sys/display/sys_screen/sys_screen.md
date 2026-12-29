# sys_screen

LVGL screens and widgets created at run time on the render adapter. Each object has an ID given from above.

## Logic

- Screens and widgets share one static table of IDs. Objects live in the render adapter's pool, and this module allocates nothing itself. The pool alone decides how much fits, so there is no separate screen limit.
- Each object has exactly one parent. A screen has none. A widget's parent is an existing object. Parents are always created before their children, so the tree has no cycles.
- Types: screen, container, label, bar, arc (a gauge), LED, chart (the last values as a line).
- A chart either takes each value as its next point, or shows a set time: then it takes its points itself, evenly from a timer, and a value holds until the next. So the time is right however often the program writes, and a hidden chart goes on. Its scale is its range or fits the values shown, in round numbers, and its axes have texts if wanted. A changed time or number of points starts it anew.
- A chart has a second line from its second value's first one on. While the scale fits the values, that line has a scale of its own at the right, on the same lines across, or both share one; a set range is always of both. With two scales the values at an axis have the colour of their line.
- A chart keeps its values with their fractions; every other value on a screen is a whole number.
- Properties are single scalar values (position and size are separate X, Y, width and height), plus text, colours, font, range, points, corner radius, border width and whether the widget is shown. A type supports a fixed set of properties. A value with zero length resets the property to its default or inherited value.
- A hidden widget keeps its values and its place, and hides everything inside it. A screen cannot be hidden: another one is shown instead.
- Shapes (rounded rectangles, circles) are containers with a radius and a border. Symbols are just text.
- The module remembers which screen is shown. The app watches it so it can mirror the display.
- A table slot is freed only when the engine reports the object deleted, whatever the reason (removal, the parent's removal, an engine reset). The table therefore never holds a dead object.

## Flow

1. Add: check the ID and the type, then (under the render lock) the parent, a free ID and the pool reserve. Then the engine creates the object.
2. Set: check that the property belongs to the type, the value size, the maximum value, and the pool room for text. Then the engine applies it. Both the app and the VM (through its screen adapter) set properties through the router, which hands the commands to the render task (`sys_render`): they run between two rounds of drawing, in the order they came.
3. Remove: deletes the object and everything inside it.
4. Show: only a screen can be shown.
5. A render reset removes every object.
6. The app stores the screens as a record that runs at start, after the render adapter is set up.

## Constraints

- Every call takes the render lock and calls the engine only while holding it.
- The table of types and properties is a separate unit. Other modules see it only through the "property size" query.
- Position and size are four separate values, so one can change while the others stay as created.
- A screen is an object like any other, made without a parent: there is one path to create objects.
- A shape is a container with a radius and a border, not a type of its own.
