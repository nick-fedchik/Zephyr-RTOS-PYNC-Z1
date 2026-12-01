import os
import matplotlib.pyplot as plt
import matplotlib.patches as mpatches

VCD_PATH = "/home/mfedchyk/github.com/nick-fedchik/drafts/DOU/capture-i2o.vcd"
OUT_DIR = "/home/mfedchyk/github.com/nick-fedchik/drafts/DOU/img"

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
    return traces, t_us

def build_step(events, t_min, t_max):
    xs, ys = [], []
    cur_val = events[0][1] if events else 1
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

traces, end_t = parse_vcd(VCD_PATH)
os.makedirs(OUT_DIR, exist_ok=True)

# 1. Full overview: 1.1 ms .. 13.0 ms
fig, axes = plt.subplots(2, 1, figsize=(13, 4.6), sharex=True, facecolor="#0F172A")
fig.subplots_adjust(hspace=0.30, top=0.81, bottom=0.14, left=0.08, right=0.97)
fig.suptitle("Lab 02 (I2C @ 400 кГц): Зависання шини SDA = 0 та аварійний Bus Recovery",
             color="#F8FAFC", fontsize=13.5, fontweight="bold", x=0.08, ha="left", y=0.95)
fig.text(0.08, 0.88,
         "PYNQ-Z1 (Zephyr RTOS) + LogicTracer @ 5 МГц · Підтяжка 2× 4.7 кОм · W 0x50: 0x5A → SDA застрягла на 11.12 мс → Bus Clear + STOP",
         color="#94A3B8", fontsize=9.8, ha="left")

for ax, (name, color) in zip(axes, [("SCL", "#00E5FF"), ("SDA", "#4ADE80")]):
    ax.set_facecolor("#1E293B")
    xs, ys = build_step(traces[name], 1100.0, 12800.0)
    xs_ms = [x / 1000.0 for x in xs]
    ax.plot(xs_ms, ys, color=color, linewidth=1.45)
    ax.fill_between(xs_ms, 0, ys, step="pre", color=color, alpha=0.14)
    ax.set_ylim(-0.2, 1.35)
    ax.set_yticks([0, 1])
    ax.set_yticklabels(["0", "1"], color="#94A3B8", fontsize=8.5)
    ax.set_ylabel(name, color=color, fontsize=11, fontweight="bold", rotation=0, labelpad=24, va="center")
    ax.grid(True, axis="x", color="#334155", linestyle="--", linewidth=0.6)
    for spine in ["top", "right"]:
        ax.spines[spine].set_visible(False)
    ax.spines["bottom"].set_color("#334155")
    ax.spines["left"].set_color("#334155")
    ax.tick_params(axis="x", colors="#94A3B8", labelsize=8.5)

axes[0].annotate("W 0x50: 0x5A (ACK)", xy=(1.35, 1.05), xytext=(1.55, 1.15),
                 color="#38BDF8", fontsize=9, fontweight="bold")
axes[1].annotate("Slave затиснув SDA = 0 (11.12 мс)", xy=(6.8, 0.08), xytext=(4.8, 0.55),
                 color="#F87171", fontsize=9.5, fontweight="bold",
                 arrowprops=dict(arrowstyle="->", color="#F87171", lw=1.1))
axes[0].annotate("Такти Bus Clear\n+ STOP", xy=(12.50, 0.95), xytext=(10.7, 1.05),
                 color="#FDE047", fontsize=9, fontweight="bold",
                 arrowprops=dict(arrowstyle="->", color="#FDE047", lw=1.1))

axes[-1].set_xlabel("Час (мс) — реальний замір PYNQ-Z1 (Zephyr RTOS) + LogicTracer", color="#CBD5E1", fontsize=10)
axes[-1].set_xlim(1.1, 12.8)
out1 = os.path.join(OUT_DIR, "04_i2c_lockup_overview.png")
plt.savefig(out1, dpi=180, facecolor=fig.get_facecolor())
plt.close(fig)
print("Saved:", out1)

# 2. Zoom on Recovery clocks + SDA release + STOP (12.46 ms .. 12.55 ms)
# Find recovery SCL edges around 12450..12600 us
t_zmin, t_zmax = 12465.0, 12550.0
fig, axes = plt.subplots(2, 1, figsize=(13, 4.8), sharex=True, facecolor="#0F172A")
fig.subplots_adjust(hspace=0.32, top=0.81, bottom=0.14, left=0.08, right=0.97)
fig.suptitle("Lab 02 (Zoom): Примусові такти SCL, звільнення SDA та умова STOP",
             color="#F8FAFC", fontsize=13.5, fontweight="bold", x=0.08, ha="left", y=0.95)
fig.text(0.08, 0.88,
         "LogicTracer @ 5 МГц · Slave відпускає SDA після тактів SCL → підтяжка 4.7 кОм повертає SDA=1 → чистий STOP",
         color="#94A3B8", fontsize=9.8, ha="left")

for ax, (name, color) in zip(axes, [("SCL", "#00E5FF"), ("SDA", "#4ADE80")]):
    ax.set_facecolor("#1E293B")
    xs, ys = build_step(traces[name], t_zmin, t_zmax)
    ax.plot(xs, ys, color=color, linewidth=1.7)
    ax.fill_between(xs, 0, ys, step="pre", color=color, alpha=0.16)
    ax.set_ylim(-0.22, 1.35)
    ax.set_yticks([0, 1])
    ax.set_yticklabels(["0", "1"], color="#94A3B8", fontsize=8.5)
    ax.set_ylabel(name, color=color, fontsize=11, fontweight="bold", rotation=0, labelpad=24, va="center")
    ax.grid(True, axis="x", color="#334155", linestyle="--", linewidth=0.6)
    for spine in ["top", "right"]:
        ax.spines[spine].set_visible(False)
    ax.spines["bottom"].set_color("#334155")
    ax.spines["left"].set_color("#334155")
    ax.tick_params(axis="x", colors="#94A3B8", labelsize=8.5)

# Find SDA release rising edge in zoom window
sda_rel = next((t for t, v in traces["SDA"] if v == 1 and t_zmin < t < t_zmax), None)
if sda_rel:
    for ax in axes:
        ax.axvline(sda_rel, color="#FDE047", linestyle=":", linewidth=1.3, alpha=0.85)
    axes[1].text(sda_rel + 1.2, 0.52, "SDA відпущено (4.7 кОм → 3.3 В)",
                 color="#FDE047", fontsize=9.2, fontweight="bold")

axes[-1].set_xlabel("Час (мкс) — реальний замір PYNQ-Z1 (Zephyr RTOS) + LogicTracer", color="#CBD5E1", fontsize=10)
axes[-1].set_xlim(t_zmin, t_zmax)
out2 = os.path.join(OUT_DIR, "05_i2c_recovery_zoom.png")
plt.savefig(out2, dpi=180, facecolor=fig.get_facecolor())
plt.close(fig)
print("Saved:", out2)
