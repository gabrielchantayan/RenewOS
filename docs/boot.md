# Boot sequence

Buttons held at startup select the system:

| Controls | System |
| --- | --- |
| No buttons | RenewOS |
| Menu or Hold switch | Original Apple OS |
| Play/Pause | Rockbox |
| Previous | RenewOS without optional extensions |
| Previous + Next | Minimal recovery without the RenewOS shell or optional extensions |

The patched Rockbox bootloader reads the first three. RenewOS checks Previous
and Next as it starts, before reading the system image. If the system image
is missing or invalid, use the installer to repair the installation.

The loader checks the sizes and CRCs of both boot files against
`/RenewOS/Firmware/active.bin`. A partial update cannot mix files from different
installations. If the new pair cannot start, the bootloader looks for a complete
legacy pair under `/Reprise/Firmware/`, then falls back to Apple firmware.

## After a crash

RenewOS shows "We ran into an error" and the path of a crash report. Press
Center to restart. The report is saved to `/RenewOS/Crashes/<report-id>.txt` at
the next start and holds the saved registers and a short piece of the stack.
Attach it when you open an issue. Holding Menu and Center, or a flat battery
before the next start, loses the report. A crash early in startup shows the
register screen and saves no report. Center restarts there too.

A crash inside an extension names it on the screen and in the report, with the
extension's repository as the place to open an issue. RenewOS skips that
extension until its `.rvx` file changes. A system component failure belongs
to RenewOS and never disables the shell through extension quarantine. The
memory and disk wake rules apply even in minimal recovery.

## RenewOS boot

```mermaid
sequenceDiagram
    actor User
    participant RB as Rockbox bootloader (NOR)
    participant Disk as iPod disk
    participant Companion as loader.bin (RAM)
    participant Apple as Apple startup and drivers
    participant OS as OSOS + CFW payload

    Note over User,RB: Power-on/reset reaches the installed bootloader
    alt Menu/Hold switch
        RB->>Apple: Enter original Apple boot path
        Note over Apple,OS: Boot original Apple OS
    else Play/Pause
        RB->>Disk: Load Rockbox
        Note over RB,Disk: Start Rockbox
    else No buttons
        RB->>Disk: Verify active.bin, renewos.bin and loader.bin in /RenewOS/Firmware
        Disk-->>RB: Files staged in RAM
        RB->>Companion: Copy bootstrap to internal RAM and enter it
        Companion->>Apple: Run patched PreEfi startup
        Apple->>Apple: Initialize hardware and dispatch DXE drivers
        Apple->>Companion: Intercept handoff before normal boot selection
        Companion->>Companion: Present staged OSOS as a RAM-backed file to Bds
        Companion->>Companion: Load OSOS and copy the 960 KiB payload reservation into place
        Companion->>OS: Enter OSOS with Apple's boot context
        OS->>OS: Native code calls CFW through patched hooks
        OS->>Disk: Read /RenewOS/System/system.rsi and check its firmware-pinned directory
        OS->>OS: Start built-in services and register the shell
        OS->>Disk: Scan /RenewOS/Extensions only in normal mode
        OS->>OS: Open the selected interface after native layout publication
    end
```

The companion adapts Apple's startup and image-loading path to the decrypted
firmware. Its Apple code patches live in RAM. Compatible companion, OSOS, and
bootloader builds share the file-loading and memory interface.

## Current memory layout

The payload starts at `0x08b3c000` and takes up to 960 KiB. The OSOS patch
starts Apple's heap at the end of the linked payload, rounded up to 4 KiB. The
companion copies the appended payload into that reservation.

Native driver initialization matters: Rockbox disk reads do not establish
that Apple's ATA and OSOS state are initialized. The companion resumes DXE
dispatch, then intercepts the transition to Bds selection. See [NOR drivers](nor.md)
and [OSOS relocation](osos.md).
