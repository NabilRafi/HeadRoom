# Demo video script (about 2.5 minutes)

## Before recording
1. Plug in the Mac. Quit Chrome, Word, Discord and Spotify: they take CPU time from the virtual machine
   and make the latency graph jumpy.
2. Start the VM in UTM and make its window full screen.
3. In the VM, open a terminal and start the GUI:
   ```bash
   cd ~/headroom/gui && ../.venv/bin/python -m headroom_gui
   ```
   Wait until the big button says **Optimizer OFF** and the table is filled.
4. Practise once without recording.

## Recording on the Mac
1. Press **Cmd+Shift+5**. Choose **Record Entire Screen**.
2. Under **Options**, choose **MacBook Pro Microphone**.
3. Click **Record**. Follow the table below.
4. To stop, click the stop button in the menu bar. The video is saved on the Desktop as a `.mov` file.
5. To cut the start or the end, open it in QuickTime Player and choose **Edit > Trim**.

## What to show and say

| Time | Show | Say (roughly) |
|---|---|---|
| 0:00 to 0:15 | The GUI, Live tab | "Headroom keeps the app you are using responsive while heavy background jobs keep every CPU busy. It is a daemon in C that retunes the Linux scheduler with real system calls." |
| 0:15 to 0:45 | Click **Start background load**. Eight `stressgen` workers appear at the top of the table: class BATCH (amber), burst 200 ms. | "Every 200 ms the daemon reads the scheduling statistics of every process from /proc, the process control block. It predicts the next CPU burst with an exponential average, like shortest-job-first, and classifies each process. These workers are CPU-bound, so they are BATCH. The optimizer is still off, so nothing changes." |
| 0:45 to 1:05 | Click **Optimizer OFF** to switch it on. The Headroom column says "demoted", Nice becomes 10, Policy BATCH. Click it again: back to 0 and OTHER. Click **Stop background load**. | "Now it calls setpriority, sched_setattr with SCHED_BATCH, and moves them into a cgroup with a low cpu.weight. Switched off, every change is undone." |
| 1:05 to 1:55 | Click **Run live demo** and wait 43 s. The probe appears in bold, "boosted". Point at the upper graph when the blue area begins. At the end, read out the line above the graphs. | "This probe stands for an interactive app: it wants to draw a frame every 5 ms. First 20 seconds of plain Linux: it waits up to (number from the graph) milliseconds for a CPU. Now with Headroom: the wait drops at once." Then read the result line. |
| 1:55 to 2:30 | **Benchmark** tab: the first figure, then scroll to "Which part of the optimizer helps". | "Measured over 15 runs of each kind: the p99 lateness fell from 28.7 to 18.1 milliseconds, 37 percent; the wait in the run queue fell 60 percent; the background work lost only 1.1 percent; the daemon used 0.57 percent of one CPU. The grey bars show that even a real-time program has 16 milliseconds here: that is the Mac pausing the virtual machine, which no Linux scheduler can remove." |
| 2:30 to 2:45 | Close the window. | "Closing the GUI ends the daemon, and every process gets its old settings back." |

## If something goes wrong
- The numbers in the live demo differ from run to run, and the lower graph (lateness) can show peaks
  when the Mac does something else. Say so, and point at the upper graph (waiting for a CPU): that part
  is what the scheduler decides.
- If the button says **Start headroomd**, click it.
- Every live demo writes its frames to `bench/results/live-<date>-<time>/` in the VM.
