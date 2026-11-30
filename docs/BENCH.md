# Human bench sheet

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
