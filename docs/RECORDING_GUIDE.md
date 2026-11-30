# Collecting remote recordings

Use Shreyas's receive-only 02_ir_rx_dump with a VS1838B on GPIO4. A person operates the serial connection and saves unedited console output. Preserve every original, including incomplete captures. Do not put credentials or other serial logs in this folder.

Use one file per press and one manifest row per file. Record the displayed temperature and all settings before the press. Include remote identifier, manufacturer/model, type (ac or sony), operation, press number and relative path. Use a new session identifier after every solver change. Record omitted or uncertain labels explicitly. Never infer them from file order. Example blank CSV:

```csv
session,remote,model,type,button,temperature,press,mode,fan,power,settings,file
```

Copy the appropriate template to `manifest.csv` in a new collection folder. The AC template schedules 22 temperature presses and six mode, fan and power-off controls. The Sony template schedules 18 digit presses. Each filename describes the planned press. Enter the observed temperature or digit yourself after the press and fill in the identity and settings. An untouched template cannot qualify a remote. [AC manifest template](recording-templates/ac.csv) · [Sony manifest template](recording-templates/sony.csv)

For a report covering two AC remotes, keep one manifest with a single header. Give each remote its own session and remote identifier. Store each remote's dumps in a separate subfolder and include that prefix in its file column, such as `first/ac-18-press-1.txt` or `second/ac-18-press-1.txt`.

For AC, record two independent presses at every whole temperature 18–28°C. Keep mode, fan, swing, timers, power and other settings fixed. Fully cover the IR emitter or turn it away while moving between values. To repeat a setting, change away and back while covered, then expose the emitter only for the requested press. Wait for silence between presses. Document whether the requested press sends what the display shows. Save mode, fan and power-off presses separately as negative controls.

Reserve 18, 21 and 28 for teaching. Reserve 19, 20 and 22–27 for scoring. Freeze the manifest and split before running any solver. The solver receives only the teaching rows. Use a separate scoring process to compare predictions with both reserved captures and publish every mismatch, abstention, unusable file and missing label. If the solver changes, use new recordings for new unseen claims.

For Sony digits, record two separate presses for 1–9 and keep the repeats inside each press together. Mark ambiguous repeat boundaries. Teach 1, 2, 4 and 9 and score 3 and 5–8. Keep this result separate from AC results.

Collection sessions expose held-out answers to the recorder. Run live prediction in a separate continuous experiment. During that demo the allowed claim is “not heard by Node A during this experiment.” An AC remote passes collection only if both recordings match at every temperature and all held-out answers are exact. Recommend prediction with two passing remotes and no wrong answers. A single passing remote leaves no backup remote. With no recordings, the demo choice is UNDECIDED.

## Score a collection

Name the CSV `manifest.csv`. For an AC remote use the button labels `temperature`, `mode`, `fan` and `power_off`. Fill in mode, fan, power and the other settings for each capture. For a Sony remote put the digit in the button column and leave temperature empty. Use distinct relative .txt or .log paths for the individual presses.

Run this command after a human collects the files. Choose a report path outside the collection.

```bash
.venv-finale/bin/python -m polyglot.predict.evaluate recordings ~/Projects/whackiest-2026/recordings --output /tmp/polyglot-recordings.json
```

The evaluator creates manifest.freeze.json beside the input CSV before solving. It checks the immutable source hashes and split on subsequent runs. A change to a source or solver requires a new collection. A clean AC prediction score and ignored power-off, mode and fan controls are separate checks in the report. Empty input yields NOT DONE and leaves the demo choice UNDECIDED.
