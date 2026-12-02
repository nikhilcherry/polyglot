# Human bench sheet

The Version 2 bench verified the flashed Node A receiver, USB status reads, and three one-shot infrared transmissions from B to A. The rows below are the qualification checklist for a complete installation. [Version 2 results and remaining checks](VERSION_2.md#what-remains-on-the-bench)

Record the operator, UTC time, firmware commit, build, board role, remote model and settings, bulb count and equipment for every run. Leave the result blank until measured. Do not enter Wi-Fi credentials. Amma's participation requires her agreement. Use the bulbs only as an agreed signal.

| Order | Human test and pass condition | Evidence and result |
|---|---|---|
| 1 | Raw capture with radio silent. Verify GPIO4 and that the firmware is for the Heltec V3. Use a receive-only bench setup. Record two distinct presses, repeats, unknowns, longest capture and sequence continuity. Check for truncation or overflow at 1023 timings. | |
| 2 | For each AC remote use the recording guide. Measure prep time, covered setting changes, power-off, modes and fan. Reject the remote if a power-off frame triggers the rule. Verify differing bits and segment boundaries do not match. | |
| 3 | Before any transmitting firmware boots, record approval for the actual radio settings, antenna, location and event. Verify firmware revision and radio gates against the approved configuration. Without approval keep transmitting builds off. | |
| 4 | Check with three allowlisted bulbs on the external 2.4 GHz network. Disconnect its internet, leave local Wi-Fi on, request explicit on and off ten times each and compare reports and visible states. Repeat separately for the optional B-hosted network before making any claim about it. | |
| 5 | Radio and Wi-Fi together. Record ACK deadline, actual ACK-to-action order, maximum loop time, delivery, bulb readback and end-to-end delay for both actions. Observe both screens under full raw capture and flash-write load separately. | |
| 6 | Remove one bulb and repeat. Disconnect Wi-Fi during a request. Switch B off before pressing, let A time out, then bring B back. Confirm failure or unknown is visible and the old action never runs later. | |
| 7 | Restart A after saving and unplug the server. Restart B and bulbs. Test a fresh press, a held button and an exact/matcher overlap. Record actions per press and reconnection time. | |
| 8 | Approve, reject, lose a save reply, reconnect, and reset. Compare the node readback with the page. Reset must preserve taught data and experiment history; lights change only by separate action. | |
| 9 | Run each stage flow ten consecutive times in its final positions with power banks, stage lights, no laptop after save, and no internet to the bulbs. Record every attempt and every failure. Time setup separately from the performance. | |
| 10 | Test the separate ONE-NODE BACKUP image. Record that no LoRa link was involved, verify its screen label and independently confirm every bulb. | |

Hardware remains NO-GO until the team records and reviews the relevant results. A LoRa ACK indicates delivery; a fresh report from each configured bulb establishes reported state. Neither measures emitted light.

Record minimum heap, largest free block, capture continuation boundaries, loss flag under deliberate stalls, maximum verified-save time, ACK service delay during writes and separate press/release evidence here: __________________.

For each bulb record model, firmware version, local communication setting, whether a request ID is echoed and whether explicit on/off and fresh state readback succeed. Keep all signing and Wi-Fi credentials out of the record. Bulbs that require unsupported signed commands cannot qualify this build.

### Physical pairing and USB bench setup

For the initial receive-only test, use the finale image with its default zero installation epoch. An unenrolled or unpaired unit cannot dispatch light requests. Powering a previously paired transmitting image requires the radio approval in row 3.

After that approval, the human operator chooses a new nonzero 32-bit installation epoch and compiles it into both boards' local settings. The pair must use the same epoch and the enrolled identities in `include/config/node_roles.h`. On each board with a blank Polyglot partition, wait for the pairing prompt, hold the board's PRG button for three seconds, release it, then click within five seconds. A successful verified provision reboots the node. Wait at least seven seconds after both reboots before the first action. A corrupt partition or mismatched identity requires human investigation. Record the pairing date and the completed boot checks here without credentials: __________________.

With USB attached, verify complete JSON lines at 115200 baud and capture the host's disconnect/reconnect status during an experiment. A physical serial bridge can drain the board's UART after the laptop stops listening. The laptop must invalidate the interrupted session. During the unplugged demo, first stop the experiment, verify its final fence and wait for the approved rule readback. Power A independently, detach the data connection, then perform two distinct presses separated by silence. Record whether both actions were observed: __________________.

### Opening the page for a physical bench run

After verifying the board, firmware and radio condition for the relevant row, a human can connect Node A over USB. From the checkout root, enter its port explicitly. This starts a separate local server for the bench and keeps its history in `data/bench`.

```bash
read -r -p "Node A serial port: " node_a_port
test -n "$node_a_port" && .venv-finale/bin/python -m polyglot.daemon --host 127.0.0.1 --port 8772 --data "$PWD/data/bench" --serial "$node_a_port"
```

Open [the local bench page](http://127.0.0.1:8772) on the same laptop. Verify the source label and connected status before collecting evidence. The serial reader uses a dedicated thread. Its automated checks ran on Linux with a serial test double. An actual USB connection and a Windows run both need human verification.
