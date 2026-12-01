import json
import os
import matplotlib.pyplot as plt
import matplotlib.patches as mpatches

VCD_PATH = "/home/mfedchyk/ZephyrOS-PYNC-Z1/labs/lab03_spi/captures/01_spi_mode0_500k.vcd"
OUT_PATH = "/home/mfedchyk/github.com/nick-fedchik/drafts/DOU/img/06_spi_mode0_fullduplex.png"

def parse_vcd(path):
    sym_to_name = {}
    traces = {}
    t_us = 0.0
    in_defs = True
    with open(path) as f:
        for line in f:
            s = line.strip()
            if not s:
                continue
            if in_defs:
                if s.startswith("$var"):
                    parts = s.split()
                    sym, name = parts[3], parts[4]
                    sym_to_name[sym] = name
                    traces[name] = []
                elif s.startswith("$enddefinitions"):
                    in_defs = False
            else:
                if s.startswith("#"):
                    t_us = int(s[1:]) / 1000.0
                elif s.startswith("$"):
                    continue
                elif len(s) >= 2 and s[0] in ("0", "1"):
                    val = int(s[0])
                    sym = s[1:]
                    if sym in sym_to_name:
                        traces[sym_to_name[sym]].append((t_us, val))
    return traces

def build_step(events, t_min, t_max):
    xs, ys = [], []
    cur_val = events[0][1] if events else 0
    for t, v in events:
        if t <= t_min:
            cur_val = v
        else:
            break
    xs.append(t_min)
    ys.append(cur_val)
    for t, v in events:
        if t <= t_min:
            continue
        if t > t_max:
            break
        xs.append(t)
        ys.append(cur_val)
        xs.append(t)
        ys.append(v)
        cur_val = v
    xs.append(t_max)
    ys.append(cur_val)
    return xs, ys

traces = parse_vcd(VCD_PATH)
t_min, t_max = 155.0, 302.0

fig, axes = plt.subplots(4, 1, figsize=(13, 6.2), sharex=True, facecolor="#0F172A")
fig.subplots_adjust(hspace=0.30, top=0.84, bottom=0.10, left=0.08, right=0.97)
fig.suptitle("Lab 03 (SPI Mode 0): Повнодуплексний обмін MOSI / MISO між PMOD JA та PMOD JB",
             color="#F8FAFC", fontsize=13.5, fontweight="bold", x=0.08, ha="left", y=0.95)
fig.text(0.08, 0.895,
         "PYNQ-Z1 (Zephyr RTOS + MicroBlaze IOP) + LogicTracer @ 10 МГц · CS=130 мкс · MOSI: 9F 00 00 00 · MISO: 00 EF 70 18 (0 помилок)",
         color="#94A3B8", fontsize=9.8, ha="left")

ch_cfg = [
    ("CS",   "#F472B6"),
    ("SCLK", "#00E5FF"),
    ("MOSI", "#4ADE80"),
    ("MISO", "#FFB300"),
]

for ax, (name, color) in zip(axes, ch_cfg):
    ax.set_facecolor("#1E293B")
    xs, ys = build_step(traces[name], t_min, t_max)
    ax.plot(xs, ys, color=color, linewidth=1.6)
    ax.fill_between(xs, 0, ys, step="pre", color=color, alpha=0.16)
    ax.set_ylim(-0.22, 1.38 if name in ("MOSI", "MISO") else 1.25)
    ax.set_yticks([0, 1])
    ax.set_yticklabels(["0", "1"], color="#94A3B8", fontsize=8.5)
    ax.set_ylabel(name, color=color, fontsize=10.8, fontweight="bold", rotation=0, labelpad=26, va="center")
    ax.grid(True, axis="x", color="#334155", linestyle="--", linewidth=0.6)
    for spine in ["top", "right"]:
        ax.spines[spine].set_visible(False)
    ax.spines["bottom"].set_color("#334155")
    ax.spines["left"].set_color("#334155")
    ax.tick_params(axis="x", colors="#94A3B8", labelsize=8.5)

# Find SCLK rising edge clusters for 4 bytes (8 rising edges per byte)
sclk_rises = [t for t, v in traces["SCLK"] if v == 1 and t_min < t < t_max]
mosi_bytes = ["0x9F (CMD)", "0x00", "0x00", "0x00"]
miso_bytes = ["0x00", "0xEF (Winbond)", "0x70", "0x18 (128Mb)"]

for b in range(4):
    idx0 = b * 8
    idx1 = b * 8 + 7
    if idx1 < len(sclk_rises):
        x0 = sclk_rises[idx0] - 1.5
        x1 = sclk_rises[idx1] + 2.0
        mid = 0.5 * (x0 + x1)
        for ax, label, fc, ec in [
            (axes[2], mosi_bytes[b], "#166534", "#4ADE80"),
            (axes[3], miso_bytes[b], "#92400E", "#FFB300"),
        ]:
            rect = mpatches.Rectangle((x0, 1.07), x1 - x0, 0.27,
                                      facecolor=fc, edgecolor=ec, linewidth=0.8, alpha=0.9)
            ax.add_patch(rect)
            ax.text(mid, 1.205, label, color="#F8FAFC", fontsize=8.2,
                    ha="center", va="center", fontweight="bold")

axes[-1].set_xlabel("Час (мкс) — реальний замір PYNQ-Z1 (Zephyr RTOS) + LogicTracer", color="#CBD5E1", fontsize=10)
axes[-1].set_xlim(t_min, t_max)

os.makedirs(os.path.dirname(OUT_PATH), exist_ok=True)
plt.savefig(OUT_PATH, dpi=180, facecolor=fig.get_facecolor())
plt.close(fig)
print("Saved:", OUT_PATH)
