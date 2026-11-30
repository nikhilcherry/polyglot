# Questions from the judges

**What does Claude contribute?** The intended MCP workflow lets Claude start an experiment, ask for a labelled capture, request a solve and lock, read results and propose a rule. Deterministic code frames the signal and searches supported explanations. A person checks the remote display, arms the final check and approves the rule. Check the current feature status before describing any step as demonstrated.

**How do we know the judge's signal was unseen?** The live experiment must start before teaching. Node A must report every capture in one continuous stream. Cover the remote during setting changes. Locking requires ruling out every pre-lock capture, and the actual signal is checked against that history again. The claim is limited to what Node A heard during this experiment. A hash lets a viewer check the integrity of the specific record.

**What if there are multiple explanations or a clock bit changes?** The required outcome is abstention whenever consistent supported explanations disagree on any bit, or search cannot finish. Two independent captures must agree at every taught temperature. Unsupported timing or unstable settings can make a remote unusable. Synthetic results and real-remote results are reported separately.

**Does below 24 mean the AC is cold?** The rule concerns the remote's signal. With 18–28°C taught coverage and a below-24 threshold, the read-back is “18–23°C, using the AC settings you taught. Temperatures below 18 aren't covered.” The system cannot tell whether the AC received the signal or what the room temperature is.

**What if the solver abstains?** Use an independently taught exact button to request the same light action. This backup needs two matching physical presses and a confirmed save. Changing to the one-node firmware is a separate, explicit hardware choice.

**Does a six-byte rule run the whole experiment?** Six bytes encode the operation, rule ID, trigger slot, destination, action and flags. A also stores separate trigger data, a versioned timing profile and a table of complete signals for a temperature matcher.

**Who can approve?** In the intended demo the page gives the person an approval control and Claude has only the allowlisted MCP tools. A local program with broader HTTP access can retrieve the page token. Demo isolation needs a verified tool list. A rule becomes active only after A verifies the persisted trigger and rule.

**What does the radio ACK prove?** B received the packet. The display can report bulb confirmation only after fresh readbacks from every allowlisted bulb match the requested state. A timeout leaves the result unknown. UDP and LoRa are unauthenticated. Use these controls only for harmless lights.

**Where is Wi-Fi involved?** B communicates with WiZ bulbs over local 2.4 GHz Wi-Fi. The external network and the optional B-hosted network each require independent human tests with internet disconnected. No automatic mode switch is planned.

**Has the radio configuration been approved?** The finale retains DriveLink's configured radio limits. A person must check the actual hardware and applicable event and regulatory approval before transmitting. No measured range, latency or regulatory exemption is claimed here.

**What existed before the event?** The original repository contained a simulated hub, MCP server, approval page and a legacy ESP32 sketch. A separate pre-event experiment generated synthetic AC timings. Shreyas supplied DriveLink and IR bring-up code. The team disclosed prebuild authorization and AI coding-tool use in the build log. Inspect local commits and bench evidence for dates and tested scope.

**Why does the November ideathon deck show a different demo?** It describes the team's earlier proposal. Slides 3–5 proposed a 433 MHz receiver, IR replay, servo, voice and optional cloud services. The finale uses receive-only IR, thirteen fixed MCP tools, human approval and explicit WiZ light commands. The current evidence comes from software checks. The human bench sheet is blank, so the physical demo remains NO-GO. Radio approval, range, latency and parts cost for the finale each need their own evidence.

**Did you demonstrate Claude live on this laptop?** We verified the installed Claude client, its active tool context and the thirteen schemas it sent to a local test endpoint. That endpoint performed no inference. The ten live model sessions remain UNVERIFIED because this environment has no credential for the isolated launcher. The offline parser labels its drafts “Offline parser, no AI” and uses the same human approval and verified node save.
