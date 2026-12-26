# device_esp_led_strip

A strip, ring or matrix of addressable LEDs (WS2812, WS2811, SK6812, with or without a white LED) on a pin of the ESP itself. It shows colours, a bar or an effect that it runs by itself, so a program only tells it what to show.

## Logic
- The strip is a picture: a colour with red, green, blue and white for each LED. Every op draws in the picture and shows it.
- One colour, a bar, dark and an effect replace the whole picture. A fill and the pixels draw over what is there and end the effect. What came last is what is seen.
- Dark on request is seen a frame later. Whoever goes on drawing after another one turned the strip off has its picture there first, with no dark flash between.
- Pixels may come in parts: nothing is shown until the part that says so.
- What is sent is the picture dimmed by the brightness, within the highest brightness of the settings, in the byte order of the LEDs' kind. The brightness holds for whatever is shown.
- A strip with no white LED leaves the white out.
- Sending takes milliseconds and nobody waits for it. A picture made while another is on its way goes out at the timer's next step; of several only the newest does.

## Effects
- An effect is a function that draws the whole strip at one moment: the place in the cycle, which cycle it is, the colour. It keeps nothing between two pictures, so a late one only skips ahead, and a test can look at any moment.
- The driver keeps the clock: it adds the time since the last step at the speed of now, so a new speed never makes the effect jump. A negative speed runs it backwards.
- The same effect asked for again goes on with its new speed and colour; another one starts from its beginning.
- To add one: a member of the effects' enum with its name for the user, its function, and its row in the table (`effects/`). The app lists the enum.

## The data line
- The RMT makes the pulses. ESP-IDF's driver hands out its channels, so there is no manager of them here: when none is free, making the device fails and says so. Another driver that needs pulses takes its channel the same way.
- The radio holds interrupts up, and a line whose memory is not refilled in time shows wrong colours until the next picture. So the first strip uses the one channel with DMA where the chip has it (ESP32-S3), and the others take the memory of the next channel too: 2 strips on an ESP32-S3, 4 on an ESP32.
- The interrupt runs while the flash is written, so the frame, the line's state and the code that makes the pulses are in internal RAM. The picture is in PSRAM.
- One set of pulse times fits every kind of LED here.

## Flow
- Create: check the settings, claim the pin, open the data line, make the strip dark.
- A timer runs only while an effect does or a picture waits.
- Suspend, also the last state before remove: dark, and it is so when the call returns. Resume shows the picture again, and an effect goes on from where it was.

## Constraints
- The pin must be the chip's own: an expander's pin is refused.
- Nothing limits the current: a strip at full white may draw 60 mA an LED. The highest brightness of the settings is the bound.
