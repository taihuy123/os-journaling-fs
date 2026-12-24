# Crash-Consistent Journaling File System with Power-Failure Injection


[![C++ crash recovery](https://github.com/taihuy123/os-journaling-fs/actions/workflows/ci.yml/badge.svg?branch=main)](https://github.com/taihuy123/os-journaling-fs/actions/workflows/ci.yml)

[Presentation slides](docs/Presentation.pptx) · [Technical report](docs/Technical_Report.pdf) · [Experiment results](evidence/summary.json)

## Run the live demo on Ubuntu

Open a terminal in the repository root. Use a Linux machine with g++ 9 or newer and the C++17 standard library. On a minimal Ubuntu installation the compiler is available in the g++ package. No root privileges, raw device access, third-party libraries or network connection are needed to run the project.

```sh
g++ -std=c++17 -O2 -Wall -Wextra -Wpedantic src/main.cpp -o jfs
./jfs demo
./jfs test
```

The five demonstrations show a leak after a direct write, a mixed file with metadata journaling, full journaling before and after commit, and recovery interrupted during replay. The first two are intentional negative controls. The program exits with an error if any outcome differs from the model.

To explore the recorded trials without compiling, download [Demo.html](evidence/Demo.html) and open it locally in a browser. Choose a preset or explore the 20 workloads and three policies. Select a transaction write and, where available, a second cut during replay. The HTML contains saved records. The C++ program runs the actual experiments.

## Continuous integration

[GitHub Actions](https://github.com/taihuy123/os-journaling-fs/actions/workflows/ci.yml) builds the simulator on Ubuntu for pushes to `main` and pull requests targeting it. You can also select **Run workflow** on the Actions page.

The job checks five demos, runs 15 tests and compares all 628 crash trials against the recorded results. It collects 540 timing samples without requiring machines to have identical latency. Open a completed run and download the **crash-recovery** artifact within 14 days to inspect the logs, raw data and offline viewer.

## Reproduce all results

From the repository root run the following commands. The first command compiles the application and runs the suite. Choose fresh directory names each time.

```sh
sh reproduce.sh --out run-01
./jfs reproduce --out run-02
cmp run-01/cuts.csv run-02/cuts.csv
cmp run-01/traces.jsonl run-02/traces.jsonl
```

Each run should produce 15 passing tests, 463 transaction-only interruptions and 165 additional trials with an interruption during recovery. The timing benchmark records 540 operations. The command also generates a new Demo.html file. Reproduction refuses to overwrite an existing results directory.

## Inspect a single case

```sh
./jfs --help
./jfs trial direct allocate 3
./jfs trial metadata overwrite 1
./jfs trial full overwrite 3
./jfs trial full overwrite 4
./jfs trial full overwrite 4 --again 1 --json
```

Cut numbers start at one. A worker sends each completed block write through a pipe before exiting with code 86 at the selected cut. The parent checks the exit status and the event sequence against an uninterrupted run. A second child can interrupt replay. The parent remounts the recovered image and verifies that this second mount performs no writes.

## Interactive file system

Run `./jfs shell` and enter the following commands. All paths are virtual. The shell discards its private disk image on normal exit.

```text
mkdir /BTS
create /BTS/file
write /BTS/file A
append /BTS/file B
cat /BTS/file
check
rename /BTS/file /BTS/notes
move /BTS/notes /notes
tree
delete /notes
delete /BTS
quit
```

The first write allocates a block. Appending B reuses that block. The reader sees AB. Use double quotes for a name or payload containing spaces.

## Results on Ubuntu 26.04.1 LTS under VMware

We compiled C++17 with g++ 15.2.0 and optimization level -O2. The guest had two virtual CPUs and used ext4 for the temporary images. Both runs produced identical crash traces and identical cuts.csv files. Timings depend on the guest and host. Each median covers 180 operations per policy per run, with nine repetitions of 20 workloads in rotating policy order.

| Policy | Cuts | Old | New | Mixed | Invalid | Recovery trials | Median 1 (ms) | Median 2 (ms) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Direct | 86 | 29 | 22 | 19 | 16 | 0 | 1.30 | 1.28 |
| Metadata only | 165 | 59 | 83 | 23 | 0 | 59 | 2.25 | 2.08 |
| Full journal | 212 | 86 | 126 | 0 | 0 | 106 | 2.43 | 2.42 |

The old/new classification compares every visible path and file byte against a separate logical model. The metadata comparison includes the bitmap, inode table, revision and directory entries. CRC32 values identify block images for display and protect redo records against accidental damage. The reference check compares the full bytes.

## Reading the free-space bitmap

Block 1 contains a little-endian 64-bit field. Bits 0 through 43 track the 44 data blocks, starting at block 20. The other 20 bits are zero padding. A **1 means free** and a **0 means allocated**. This follows Silberschatz, Galvin and Gagne, *Operating System Concepts*, 10th ed., section 14.5.1, p. 579.

Run ./jfs trial direct allocate 3 --json and inspect bitmap_at_mount. The field captures the state before recovery. 

| Disk state | Bit 0 (block 20) | Bit 1 (block 21) | Bit 2 (block 22) |
| --- | ---: | ---: | ---: |
| Newly formatted | 1 | 1 | 1 |
| After /keep claims block 20 | 0 | 1 | 1 |
| After write 3 updates the bitmap | 0 | 0 | 0 |

At cut 3, block 20 belongs to /keep. The inode for /work/a still refers to no blocks, so blocks 21 and 22 are allocated without an owner. The checker reports both leaks. The format tag JFS9CPP2 prevents older disk images from being interpreted with reversed bit meanings.

## Source and evidence

[Run 1](evidence/) and [run 2](evidence/replication/) include test logs, raw traces, per-operation timings and an offline viewer. The [build log](evidence/build.log) records the compiler command and both runs.

| File | Role |
| --- | --- |
| src/main.cpp | CLI, interactive shell and program entry |
| src/disk.hpp | Block layout, CRC32, binary records, pwrite, fsync and write policies |
| src/filesystem.hpp | Inodes, paths, allocation, validation and recovery |
| src/workloads.hpp | Setup, 20 workload definitions and independent logical model |
| src/trials.hpp | Child processes, waitpid, trace verification and demo cases |
| src/experiment.hpp | Sweep, benchmark, summaries and offline viewer generation |
| src/tests.hpp | 15 functional, boundary and corruption tests |
| src/explorer.html | Offline viewer template embedded with recorded trials by the program |

The image contains 64 blocks of 4 KiB. Blocks 0–4 hold the superblock, bitmap, inode table, directory and commit record. Blocks 5–19 hold redo images. Blocks 20–63 hold file data. Files are limited to 48 KiB, names to 32 UTF-8 bytes and the inode table to 32 entries including the root. Each worker has a 20-second alarm. Temporary images are removed when the parent exits normally.

The guest stays powered on. We simulate failure between completed, synchronized writes to private regular files. The safety claim assumes one writer and ordered, atomic 4 KiB writes. The measurements do not prove behavior under physical power loss, device reordering or concurrent transactions.

## References

- Operating Systems: Three Easy Pieces, chapter 42, [Crash Consistency](https://pages.cs.wisc.edu/~remzi/OSTEP/file-journaling.pdf).
- Linux manual pages for [pwrite](https://man7.org/linux/man-pages/man2/pwrite.2.html), [fsync](https://man7.org/linux/man-pages/man2/fsync.2.html) and [waitpid](https://man7.org/linux/man-pages/man2/waitpid.2.html).
