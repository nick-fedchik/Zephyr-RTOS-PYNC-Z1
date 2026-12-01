import json
import os
import matplotlib.pyplot as plt
import matplotlib.patches as mpatches

CAP_DIR = "/home/mfedchyk/ZephyrOS-PYNC-Z1/labs/lab01_uart/captures"

def parse_vcd(path):
    """Parse LogicTracer VCD into {symbol: [(t_us, val), ...]} and end_t_us."""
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

def plot_overview(vcd_name, json_name, png_name, title, subtitle):
    traces, end_t = parse_vcd(os.path.join(CAP_DIR, vcd_name))
    with open(os.path.join(CAP_DIR, json_name)) as f:
        meta = json.load(f)

    t_min, t_max = 1000.0, min(end_t, 9500.0)
    ch_order = [("TX", "#00E5FF"), ("RTS", "#FFB300"), ("MARKER", "#FF5252")]

    fig, axes = plt.subplots(3, 1, figsize=(13, 5.4), sharex=True,
                             facecolor="#0F172A")
    fig.subplots_adjust(hspace=0.28, top=0.84, bottom=0.12, left=0.09, right=0.97)

    fig.suptitle(title, color="#F8FAFC", fontsize=13.5, fontweight="bold", x=0.09, ha="left", y=0.95)
    fig.text(0.09, 0.895, subtitle, color="#94A3B8", fontsize=9.8, ha="left")

    for ax, (name, color) in zip(axes, ch_order):
        ax.set_facecolor("#1E293B")
        xs, ys = build_step(traces[name], t_min, t_max)
        xs_ms = [x / 1000.0 for x in xs]
        ax.plot(xs_ms, ys, color=color, linewidth=1.35)
        ax.fill_between(xs_ms, 0, ys, step="pre", color=color, alpha=0.14)
        ax.set_ylim(-0.2, 1.3)
        ax.set_yticks([0, 1])
        ax.set_yticklabels(["0", "1"], color="#94A3B8", fontsize=8.5)
        ax.set_ylabel(name, color=color, fontsize=10.5, fontweight="bold", rotation=0, labelpad=28, va="center")
        ax.grid(True, axis="x", color="#334155", linestyle="--", linewidth=0.6)
        for spine in ["top", "right"]:
            ax.spines[spine].set_visible(False)
        ax.spines["bottom"].set_color("#334155")
        ax.spines["left"].set_color("#334155")
        ax.tick_params(axis="x", colors="#94A3B8", labelsize=8.5)

    axes[-1].set_xlabel("Час (мс) — захоплення LogicTracer @ 5 МГц (PYNQ-Z1 Zephyr RTOS)", color="#CBD5E1", fontsize=10)
    axes[-1].set_xlim(t_min / 1000.0, t_max / 1000.0)

    out_path = os.path.join(CAP_DIR, png_name)
    plt.savefig(out_path, dpi=180, facecolor=fig.get_facecolor())
    plt.close(fig)
    print("Saved:", out_path)

def plot_rts_zoom():
    traces, _ = parse_vcd(os.path.join(CAP_DIR, "02_uart_500k_rts_cts.vcd"))
    with open(os.path.join(CAP_DIR, "02_uart_500k_rts_cts.json")) as f:
        meta = json.load(f)

    # Find first rising edge of RTS
    rts_rise_us = next(t for t, v in traces["RTS"] if v == 1 and t > 1000.0)
    t_min = rts_rise_us - 150.0
    t_max = rts_rise_us + 250.0

    # Extract decoded UART frames in [t_min, t_max]
    sample_period_us = 1e6 / meta["capture"]["sample_rate_hz"]
    frames = []
    for dec in meta.get("decoded", []):
        for fr in dec.get("transactions", []):
            s_us = fr["start_sample"] * sample_period_us
            e_us = fr["end_sample"] * sample_period_us
            if e_us >= t_min and s_us <= t_max:
                val = fr.get("summary", "")
                frames.append((s_us, e_us, val))

    fig, axes = plt.subplots(3, 1, figsize=(13, 5.8), sharex=True, facecolor="#0F172A")
    fig.subplots_adjust(hspace=0.34, top=0.83, bottom=0.12, left=0.09, right=0.97)
    fig.suptitle("Lab 01 (Zoom): Миттєва зупинка UART TX по фронту RTS на швидкості 500 кбод",
                 color="#F8FAFC", fontsize=13.5, fontweight="bold", x=0.09, ha="left", y=0.95)
    fig.text(0.09, 0.89,
             f"LogicTracer @ 5 МГц · Роздільність 200 нс · Підйом RTS @ {rts_rise_us/1000:.3f} мс → TX зупиняється на Stop-біті",
             color="#94A3B8", fontsize=9.8, ha="left")

    ch_order = [("TX", "#00E5FF"), ("RTS", "#FFB300"), ("MARKER", "#FF5252")]
    for ax, (name, color) in zip(axes, ch_order):
        ax.set_facecolor("#1E293B")
        xs, ys = build_step(traces[name], t_min, t_max)
        ax.plot(xs, ys, color=color, linewidth=1.6)
        ax.fill_between(xs, 0, ys, step="pre", color=color, alpha=0.16)
        ax.axvline(rts_rise_us, color="#FFB300", linestyle=":", linewidth=1.2, alpha=0.8)
        ax.set_ylim(-0.25, 1.45 if name == "TX" else 1.25)
        ax.set_yticks([0, 1])
        ax.set_yticklabels(["0", "1"], color="#94A3B8", fontsize=8.5)
        ax.set_ylabel(name, color=color, fontsize=10.5, fontweight="bold", rotation=0, labelpad=28, va="center")
        ax.grid(True, axis="x", color="#334155", linestyle="--", linewidth=0.6)
        for spine in ["top", "right"]:
            ax.spines[spine].set_visible(False)
        ax.spines["bottom"].set_color("#334155")
        ax.spines["left"].set_color("#334155")
        ax.tick_params(axis="x", colors="#94A3B8", labelsize=8.5)

    # Annotate decoded UART bytes on TX axis
    tx_ax = axes[0]
    for s_us, e_us, val in frames:
        mid = 0.5 * (max(s_us, t_min) + min(e_us, t_max))
        rect = mpatches.Rectangle((s_us, 1.08), e_us - s_us, 0.28,
                                  facecolor="#0284C7", edgecolor="#38BDF8", linewidth=0.8, alpha=0.85)
        tx_ax.add_patch(rect)
        tx_ax.text(mid, 1.22, f"{val}", color="#F8FAFC", fontsize=7.8,
                   ha="center", va="center", fontweight="bold")

    tx_ax.text(rts_rise_us + 8, 0.55, "RTS=1 → TX утримує Stop-біт (IDLE)",
               color="#FDE047", fontsize=9.2, fontweight="bold")

    axes[-1].set_xlabel("Час (мкс) — реальний замір PYNQ-Z1 (Zephyr RTOS) + LogicTracer", color="#CBD5E1", fontsize=10)
    axes[-1].set_xlim(t_min, t_max)

    out_path = os.path.join(CAP_DIR, "03_uart_rts_zoom.png")
    plt.savefig(out_path, dpi=180, facecolor=fig.get_facecolor())
    plt.close(fig)
    print("Saved:", out_path)

plot_overview(
    "01_uart_500k_no_fc.vcd",
    "01_uart_500k_no_fc.json",
    "01_uart_500k_no_fc.png",
    "Lab 01 (Без RTS/CTS): Переповнення FIFO під час паузи CPU (500 кбод, 256 байт)",
    "LogicTracer @ 5 МГц · MARKER=1 (2.519 мс) — пауза CPU · RTS=0 · TX шле без зупинки → Overrun Error (втрата даних)"
)

plot_overview(
    "02_uart_500k_rts_cts.vcd",
    "02_uart_500k_rts_cts.json",
    "02_uart_500k_rts_cts.png",
    "Lab 01 (Із апаратним RTS/CTS): Детермінована пауза передачі (500 кбод, 256 байт)",
    "LogicTracer @ 5 МГц · MARKER=1 (2.501 мс) → RTS піднімається на 1.364 мс → TX миттєво стає на паузу (0 помилок UART)"
)

plot_rts_zoom()
