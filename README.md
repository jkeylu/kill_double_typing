# kill_double_typing

## How to compile

```sh
g++ -std=c++11 -O2 -Wall -Wextra -pthread -o kill_double_typing kill_double_typing.cpp -framework ApplicationServices
```

## How to use

```sh
./kill_double_typing --delay-all-keys --default-delay-duration 40 --delay-key b:60 --delay-key g:80 --delay-key j:60 --delay-key n:80 --delay-key x:60
```

Thresholds are in milliseconds. Input is immediate, and normal key repeat is
preserved. Higher thresholds may also suppress intentional rapid presses.

For thresholds above 40 ms, a stable hold shortens the required gap between
release and the next press to 75% of the threshold, with a 40 ms minimum.
A hold is stable if at least one full threshold elapsed from the last down
event (including a repeated or blocked down) to release. Short presses keep
the full gap, including after a blocked release. Thresholds of 40 ms or less
are unchanged.

For example, with `n:80`, holding `n` for 90 ms and releasing it for 70 ms
allows the next press immediately. Diagnostics label this decision
`reason=stable_repress`. A bounce in the same 60–79 ms range can also pass
after a stable hold.

## How to run as service

```sh
sudo install -o root -g wheel -m 755 kill_double_typing /usr/local/bin/kill_double_typing
sudo cp kill_double_typing.plist /Library/LaunchDaemons/
sudo launchctl bootstrap system /Library/LaunchDaemons/kill_double_typing.plist

# stop the service
# sudo launchctl bootout system /Library/LaunchDaemons/kill_double_typing.plist
```

To upgrade: `bootout`, replace the executable, then `bootstrap`. Preserve your
plist arguments and run only one instance at a time.

After an event tap timeout, the filter clears key state and tries to re-enable
the tap immediately. If that fails, it retries after delays of 1, 2 and 4
seconds. After the last failure it exits with status 1 so the supplied
`KeepAlive` service can restart it. A user-initiated disable cancels pending
retries and leaves the tap disabled.

## Logs and diagnostics

Service logs are written to `/var/log/kill_double_typing.log`, with a summary
of blocked events every minute:

```text
2026-11-15 19:42:25 - summary since="2026-11-15 19:41:25" keycode=45 char=n blocked_down=2 blocked_up=2
```

`since` marks the interval start; the leading timestamp marks its end. `char`
is the physical key label. `blocked_down` and `blocked_up` count presses and
releases separately, not characters.

For missed repeats or unwanted filtering, add `--diagnose-seconds 120` to log
each monitored event and decision for two minutes. Filtering continues afterward.
For the service, add these entries to `ProgramArguments` and restart:

```xml
<string>--diagnose-seconds</string>
<string>120</string>
```

Remove these entries after troubleshooting to avoid tracing on every restart.

## Offline tests

Tests cover filtering, recovery, and logging without intercepting real keyboard input.

```sh
g++ -std=c++11 -O1 -g -Wall -Wextra -pthread -fsanitize=address,undefined -fno-sanitize-recover=all kill_double_typing_tests.cpp -framework ApplicationServices -o /tmp/kill_double_typing_tests
/tmp/kill_double_typing_tests
```

## Troubleshooting

Everytime you get following error:

```
failed to create event tap
```

1. Go to "System settings" > "Privacy & Security" > "Accessibility".
2. Remove "kill_double_typing" (if exists), then add "kill_double_typing".

## Acknowledgement

The initial code was copied from "[解决 MacBook 键盘双击问题](https://sf-zhou.github.io/productivity/solve_macbook_typing_double.html)".
