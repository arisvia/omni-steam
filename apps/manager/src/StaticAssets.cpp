#include "StaticAssets.h"

#include <string>

#include "OmniPlatform/OmniBuildInfo.h"

namespace Manager {

namespace {
const char* kRawIndexHtml = R"rawhtml(<!DOCTYPE html>
<html lang="zh-CN">
<head>
    <meta charset="UTF-8">
    <meta name="color-scheme" content="dark">
    <meta name="theme-color" content="#070b14">
    <title>OmniSteam</title>
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <!-- Local system font stack only: external Google Fonts blocks first paint in CN networks -->
    <style>
        :root {
            --font-sans: 'Inter', -apple-system, BlinkMacSystemFont, "Segoe UI", "PingFang SC", "Microsoft YaHei", sans-serif;
            --font-mono: 'JetBrains Mono', "Cascadia Code", "Consolas", monospace;
            --bg-base: #070b14;
            --bg-card: rgba(18, 27, 46, 0.46);
            --bg-card-subtle: rgba(255, 255, 255, 0.045);
            --border: rgba(255, 255, 255, 0.085);
            --border-strong: rgba(255, 255, 255, 0.16);
            --primary: #38bdf8;
            --primary-soft: rgba(56, 189, 248, 0.14);
            --primary-hover: #7dd3fc;
            --violet: #818cf8;
            --accent: #38bdf8;
            --success: #34d399;
            --success-soft: rgba(52, 211, 153, 0.12);
            --danger: #fb7185;
            --danger-soft: rgba(251, 113, 133, 0.12);
            --warning: #fbbf24;
            --warning-soft: rgba(251, 191, 36, 0.12);
            --text-main: #f1f5f9;
            --text-muted: #94a3b8;
            --text-sub: #64748b;
            --radius: 22px;
            --radius-md: 16px;
            --radius-sm: 12px;
            --glass-blur: blur(14px) saturate(135%);
            --shadow-glass: 0 20px 50px -20px rgba(0, 0, 0, 0.65), 0 1px 0 0 rgba(255, 255, 255, 0.06) inset;
            --ease-spring: cubic-bezier(0.22, 1.25, 0.36, 1);
            --ease-out: cubic-bezier(0.16, 1, 0.3, 1);
        }
        * { box-sizing: border-box; margin: 0; padding: 0; }
        html, body {
            width: 100%;
            height: 100%;
            overflow: hidden;
            background: var(--bg-base);
            color: var(--text-main);
            font-family: var(--font-sans);
            -webkit-font-smoothing: antialiased;
            -moz-osx-font-smoothing: grayscale;
            text-rendering: optimizeLegibility;
        }

        /* Ambient aurora background */
        .aurora-bg {
            position: fixed;
            inset: 0;
            overflow: hidden;
            pointer-events: none;
            z-index: 0;
            background: radial-gradient(ellipse at 50% -10%, #132240 0%, #070b14 65%);
        }
        .orb {
            position: absolute;
            border-radius: 50%;
            /* No CSS blur(): radial-gradient already has a soft falloff. Using
               blur(95px) under backdrop-filter forced full-screen re-blurring. */
            opacity: 0.3;
        }
        /* Static ambient glow: an animated backdrop behind backdrop-filter
           forces Chrome to re-blur every glass panel on every frame (13 FPS).
           Pointer-tracked highlights (.glass::before) stay interactive. */
        .orb-1 { width: 760px; height: 760px; left: -180px; top: -220px; background: radial-gradient(circle, rgba(14,165,233,0.85) 0%, rgba(14,165,233,0) 68%); }
        .orb-2 { width: 820px; height: 820px; right: -220px; top: -180px; background: radial-gradient(circle, rgba(99,102,241,0.8) 0%, rgba(99,102,241,0) 68%); }
        .orb-3 { width: 700px; height: 700px; left: 36%; bottom: -280px; background: radial-gradient(circle, rgba(16,185,129,0.75) 0%, rgba(16,185,129,0) 68%); opacity: 0.2; }
        @keyframes drift1 { to { transform: translate(140px, 90px) scale(1.15); } }
        @keyframes drift2 { to { transform: translate(-160px, 120px) scale(1.1); } }
        @keyframes drift3 { to { transform: translate(-120px, -110px) scale(1.2); } }
        .aurora-bg::after {
            content: "";
            position: absolute;
            inset: 0;
            opacity: 0.025;
            background-image: url("data:image/svg+xml,%3Csvg viewBox='0 0 200 200' xmlns='http://www.w3.org/2000/svg'%3E%3Cfilter id='n'%3E%3CfeTurbulence type='fractalNoise' baseFrequency='0.85' numOctaves='3' stitchTiles='stitch'/%3E%3C/filter%3E%3Crect width='100%25' height='100%25' filter='url(%23n)'/%3E%3C/svg%3E");
        }

        /* Shared liquid glass surface with pointer-tracking specular highlight */
        .glass {
            position: relative;
            /* Frosted-gradient surface instead of live backdrop-filter: visually
               identical over the static aurora backdrop, but eliminates per-frame
               CPU Gaussian blurs when modals or dropdowns stack on top. */
            background: linear-gradient(145deg, rgba(25, 38, 66, 0.86) 0%, rgba(13, 21, 37, 0.9) 100%);
            border: 1px solid var(--border);
            box-shadow: var(--shadow-glass);
        }
        .glass::before {
            content: "";
            position: absolute;
            inset: 0;
            border-radius: inherit;
            pointer-events: none;
            opacity: 0;
            transition: opacity 0.4s ease;
            background: radial-gradient(420px circle at var(--mx, 50%) var(--my, 0%), rgba(125, 211, 252, 0.09), transparent 45%);
        }
        .glass:hover::before { opacity: 1; }

        .app-layout {
            position: relative;
            z-index: 1;
            width: 100%;
            height: 100dvh;
            display: flex;
            flex-direction: column;
            padding: 18px 24px 20px;
            gap: 14px;
        }

        /* Entrance choreography */
        @keyframes riseIn {
            from { opacity: 0; transform: translateY(18px) scale(0.985); }
            to { opacity: 1; transform: translateY(0) scale(1); }
        }
        .navbar { animation: riseIn 0.6s var(--ease-out) both; }
        .core-panel { animation: riseIn 0.65s 0.06s var(--ease-out) both; }
        .workspace > .panel-card:nth-child(1) { animation: riseIn 0.7s 0.12s var(--ease-out) both; }
        .workspace > .panel-card:nth-child(2) { animation: riseIn 0.7s 0.18s var(--ease-out) both; }

        /* Top Bar */
        .navbar {
            display: flex;
            justify-content: space-between;
            align-items: center;
            gap: 16px;
            border-radius: var(--radius);
            padding: 13px 20px;
            flex-shrink: 0;
        }
        .brand { display: flex; align-items: center; gap: 13px; flex-shrink: 0; }
        .brand-icon {
            width: 42px;
            height: 42px;
            border-radius: 13px;
            display: grid;
            place-items: center;
            background: linear-gradient(135deg, rgba(56, 189, 248, 0.26), rgba(129, 140, 248, 0.2));
            border: 1px solid rgba(125, 211, 252, 0.28);
            box-shadow: 0 0 26px rgba(56, 189, 248, 0.22), inset 0 1px 0 rgba(255, 255, 255, 0.2);
            transition: transform 0.4s var(--ease-spring), box-shadow 0.4s ease;
        }
        .brand:hover .brand-icon { transform: rotate(-8deg) scale(1.08); box-shadow: 0 0 34px rgba(56, 189, 248, 0.38), inset 0 1px 0 rgba(255, 255, 255, 0.3); }
        .brand-icon svg { width: 24px; height: 24px; }
        .brand-title-group { display: flex; flex-direction: column; gap: 2px; }
        .brand-name {
            font-size: 20px;
            font-weight: 800;
            letter-spacing: -0.03em;
            line-height: 1.1;
            background: linear-gradient(115deg, #ffffff 15%, #bae6fd 55%, #c7d2fe 95%);
            -webkit-background-clip: text;
            background-clip: text;
            -webkit-text-fill-color: transparent;
        }
        .brand-sub { font-size: 10.5px; color: var(--text-sub); letter-spacing: 0.08em; text-transform: uppercase; font-weight: 600; }
        .version-chip {
            background: rgba(56, 189, 248, 0.1);
            border: 1px solid rgba(56, 189, 248, 0.22);
            color: #7dd3fc;
            font-family: var(--font-mono);
            font-size: 11px;
            font-weight: 600;
            padding: 3px 9px;
            border-radius: 999px;
            align-self: center;
        }
        .status-indicators { display: flex; align-items: center; gap: 8px; flex-wrap: wrap; justify-content: flex-end; }
        .nav-sep { width: 1px; height: 24px; background: var(--border); margin: 0 3px; }
        .status-pill {
            display: inline-flex;
            align-items: center;
            gap: 7px;
            background: rgba(255, 255, 255, 0.035);
            border: 1px solid var(--border);
            padding: 7px 12px;
            border-radius: 999px;
            font-family: var(--font-mono);
            font-size: 11.5px;
            color: var(--text-muted);
            white-space: nowrap;
            transition: border-color 0.3s ease, background 0.3s ease;
        }
        .status-pill svg { width: 14px; height: 14px; opacity: 0.85; }
        .dot { position: relative; width: 8px; height: 8px; border-radius: 50%; background: var(--text-sub); flex-shrink: 0; transition: background 0.3s ease; }
        .dot.online { background: var(--success); box-shadow: 0 0 10px rgba(52, 211, 153, 0.75); }
        .dot.warning { background: var(--warning); box-shadow: 0 0 10px rgba(251, 191, 36, 0.65); }
        /* Static soft glow instead of a continuously scaling ping ring: an
           animated pseudo-element inside a backdrop-filtered surface forced
           the whole glass panel to re-blur its backdrop every frame (20 FPS). */
        .dot.online { box-shadow: 0 0 0 3px rgba(52, 211, 153, 0.14), 0 0 10px rgba(52, 211, 153, 0.7); }
        .dot.warning { box-shadow: 0 0 0 3px rgba(251, 191, 36, 0.14), 0 0 10px rgba(251, 191, 36, 0.6); }

        /* Core Banner */
        .core-panel {
            border-radius: var(--radius);
            padding: 15px 20px;
            display: flex;
            justify-content: space-between;
            align-items: center;
            gap: 20px;
            flex-shrink: 0;
        }
        .core-info { display: flex; flex-direction: column; gap: 9px; min-width: 0; flex: 1; }
        .core-header { display: flex; align-items: center; gap: 10px; flex-wrap: wrap; }
        .core-title { font-size: 14.5px; font-weight: 700; color: var(--text-main); letter-spacing: -0.01em; }
        .hook-count-badge {
            font-family: var(--font-mono);
            font-size: 11px;
            font-weight: 600;
            padding: 3px 9px;
            border-radius: 999px;
            background: var(--success-soft);
            color: var(--success);
            border: 1px solid rgba(52, 211, 153, 0.25);
            cursor: pointer;
            transition: all 0.25s ease;
            display: inline-flex;
            align-items: center;
            gap: 5px;
        }
        .hook-count-badge:hover { background: rgba(52, 211, 153, 0.2); transform: translateY(-1px); }
        .hook-count-badge .chevron { display: inline-block; transition: transform 0.35s var(--ease-spring); font-size: 10px; }
        .hook-count-badge.expanded .chevron { transform: rotate(180deg); }
        .core-target { font-size: 11.5px; color: var(--text-sub); font-family: var(--font-mono); }

        .hook-tag-row {
            display: grid;
            grid-template-rows: 0fr;
            transition: grid-template-rows 0.45s var(--ease-out), margin-top 0.4s ease;
        }
        .hook-tag-row.open { grid-template-rows: 1fr; }
        .hook-tag-inner { overflow: hidden; min-height: 0; display: flex; flex-wrap: wrap; gap: 6px; }
        .hook-pill {
            font-family: var(--font-mono);
            font-size: 10.5px;
            padding: 4px 9px;
            border-radius: 8px;
            background: rgba(255, 255, 255, 0.035);
            border: 1px solid var(--border);
            color: var(--text-sub);
            transition: all 0.25s ease;
        }
        .hook-pill.active {
            background: rgba(52, 211, 153, 0.08);
            border-color: rgba(52, 211, 153, 0.22);
            color: #6ee7b7;
        }
        .core-controls { display: flex; align-items: center; gap: 8px; flex-shrink: 0; flex-wrap: wrap; justify-content: flex-end; }

        /* Workspace Grid */
        .workspace {
            flex: 1;
            min-height: 0;
            display: grid;
            grid-template-columns: minmax(0, 1.12fr) minmax(0, 0.88fr);
            gap: 16px;
        }
        .panel-card {
            border-radius: var(--radius);
            padding: 20px 22px;
            display: flex;
            flex-direction: column;
            height: 100%;
            min-height: 0;
            overflow: hidden;
        }
        .panel-header {
            display: flex;
            justify-content: space-between;
            align-items: center;
            gap: 12px;
            margin-bottom: 16px;
            flex-shrink: 0;
        }
        .panel-title { font-size: 15.5px; font-weight: 700; color: var(--text-main); display: flex; align-items: center; gap: 10px; letter-spacing: -0.01em; }
        .panel-title-icon {
            width: 30px; height: 30px; border-radius: 10px;
            display: inline-grid; place-items: center;
            background: rgba(56, 189, 248, 0.1); border: 1px solid rgba(56, 189, 248, 0.18); color: #7dd3fc;
        }
        .panel-title-icon svg { width: 16px; height: 16px; }
        .count-badge {
            font-family: var(--font-mono); font-size: 11.5px; font-weight: 600;
            padding: 2px 9px; border-radius: 999px;
            background: rgba(255, 255, 255, 0.06); color: var(--text-muted); border: 1px solid var(--border);
        }
        .header-tools { display: flex; align-items: center; gap: 8px; }

        /* Form controls */
        select, input[type="text"], input[type="password"] {
            background: rgba(6, 11, 22, 0.62);
            background: rgba(11, 19, 35, 0.92);
            border: 1px solid var(--border);
            color: var(--text-main);
            border-radius: var(--radius-sm);
            padding: 10px 13px;
            font-size: 13px;
            font-family: inherit;
            outline: none;
            transition: border-color 0.25s ease, box-shadow 0.25s ease, background 0.25s ease;
        }
        select { cursor: pointer; color-scheme: dark; }
        select option { background: #0f172a; color: var(--text-main); }
        select.native-select-proxy {
            position: absolute; width: 1px; height: 1px; opacity: 0; pointer-events: none;
            margin: 0; padding: 0; border: 0; left: -9999px;
        }

        /* Custom liquid glass select */
        .glass-select { position: relative; display: inline-block; flex-shrink: 0; }
        .gs-trigger {
            display: inline-flex; align-items: center; justify-content: space-between; gap: 10px;
            width: 100%; min-width: 148px;
            background: rgba(8, 15, 28, 0.68);
            background: rgba(11, 19, 35, 0.92);
            border: 1px solid var(--border); color: var(--text-main);
            border-radius: var(--radius-sm); padding: 9px 12px; font-size: 12.5px; font-weight: 600;
            box-shadow: inset 0 1px 0 rgba(255, 255, 255, 0.05);
        }
        .gs-trigger:hover:not(:disabled) { background: rgba(15, 25, 44, 0.82); border-color: var(--border-strong); transform: none; box-shadow: 0 0 0 1px rgba(56, 189, 248, 0.12); }
        .gs-trigger.open {
            border-color: rgba(56, 189, 248, 0.55);
            background: rgba(12, 23, 42, 0.92);
            box-shadow: 0 0 0 4px rgba(56, 189, 248, 0.1);
        }
        .gs-label { white-space: nowrap; overflow: hidden; text-overflow: ellipsis; display: flex; align-items: center; gap: 7px; }
        .gs-chevron { width: 14px; height: 14px; color: var(--text-muted); transition: transform 0.32s var(--ease-spring), color 0.2s ease; flex-shrink: 0; }
        .gs-trigger.open .gs-chevron { transform: rotate(180deg); color: var(--primary); }
        .gs-menu {
            position: fixed; z-index: 1500;
            min-width: 148px; width: 160px; max-width: 260px;
            padding: 6px; border-radius: 15px;
            background: linear-gradient(155deg, rgba(24, 36, 60, 0.88), rgba(11, 19, 34, 0.94));
            /* no backdrop-filter for zero-compositing-cost glass look */
            border: 1px solid rgba(255, 255, 255, 0.14);
            box-shadow: 0 20px 50px -12px rgba(0, 0, 0, 0.78), 0 0 0 1px rgba(56, 189, 248, 0.08), inset 0 1px 0 rgba(255, 255, 255, 0.1);
            display: none; flex-direction: column; gap: 3px;
            transform-origin: top center;
        }
        .gs-menu.open { display: flex; animation: menuPop 0.28s var(--ease-spring) both; }
        @keyframes menuPop {
            from { opacity: 0; transform: translateY(-6px) scale(0.95); }
            to { opacity: 1; transform: translateY(0) scale(1); }
        }
        .gs-option {
            width: 100%; padding: 8px 11px; border-radius: 10px; border: 1px solid transparent;
            background: transparent; color: var(--text-muted); font-size: 12.5px; font-weight: 600;
            justify-content: space-between; text-align: left; box-shadow: none;
        }
        .gs-option:hover, .gs-option.focused:not(:disabled) {
            background: rgba(56, 189, 248, 0.1); color: var(--text-main); transform: none;
            box-shadow: none; border-color: rgba(56, 189, 248, 0.15);
        }
        .gs-option.selected {
            background: linear-gradient(90deg, rgba(56, 189, 248, 0.18), rgba(99, 102, 241, 0.12));
            border-color: rgba(56, 189, 248, 0.28); color: #e0f2fe;
        }
        .gs-check { width: 14px; height: 14px; opacity: 0; color: #7dd3fc; flex-shrink: 0; transition: opacity 0.2s ease; }
        .gs-option.selected .gs-check { opacity: 1; }
        input::placeholder { color: #52607a; }
        select:hover, input:hover { border-color: var(--border-strong); }
        select:focus, input[type="text"]:focus, input[type="password"]:focus {
            border-color: rgba(56, 189, 248, 0.6);
            background: rgba(8, 15, 30, 0.85);
            box-shadow: 0 0 0 4px rgba(56, 189, 248, 0.12);
        }
        input[type="text"] { flex: 1; min-width: 0; }
        .search-bar { display: flex; gap: 10px; margin-bottom: 14px; flex-shrink: 0; }
        .search-bar select { width: 144px; flex-shrink: 0; }

        /* Buttons */
        button, a.btn {
            font-family: inherit;
            padding: 9px 15px;
            border-radius: var(--radius-sm);
            font-size: 12.5px;
            font-weight: 600;
            cursor: pointer;
            border: 1px solid transparent;
            display: inline-flex;
            align-items: center;
            justify-content: center;
            gap: 6px;
            text-decoration: none;
            white-space: nowrap;
            position: relative;
            overflow: hidden;
            transition: transform 0.28s var(--ease-spring), background 0.25s ease, border-color 0.25s ease, box-shadow 0.28s ease, color 0.25s ease, opacity 0.2s ease;
        }
        button:active:not(:disabled) { transform: scale(0.96); }
        button:disabled { opacity: 0.55; cursor: not-allowed; }
        button:focus-visible, a.btn:focus-visible { outline: 2px solid var(--primary); outline-offset: 2px; }
        button svg, a.btn svg { width: 14px; height: 14px; flex-shrink: 0; }

        .btn-primary {
            background: linear-gradient(135deg, #38bdf8 0%, #0ea5e9 50%, #6366f1 130%);
            color: #04121f;
            border-color: rgba(186, 230, 253, 0.45);
            box-shadow: 0 8px 24px -8px rgba(14, 165, 233, 0.6), inset 0 1px 0 rgba(255, 255, 255, 0.35);
        }
        .btn-primary:hover:not(:disabled) {
            transform: translateY(-2px);
            box-shadow: 0 12px 30px -8px rgba(14, 165, 233, 0.8), inset 0 1px 0 rgba(255, 255, 255, 0.5);
            filter: brightness(1.07);
        }
        /* Liquid sheen sweep on primary hover */
        .btn-primary::after {
            content: "";
            position: absolute;
            top: 0; left: -120%; width: 60%; height: 100%;
            background: linear-gradient(100deg, transparent, rgba(255, 255, 255, 0.38), transparent);
            transform: translateX(0) skewX(-20deg);
            transition: transform 0.65s ease;
            pointer-events: none;
            will-change: transform;
        }
        .btn-primary:hover::after { transform: translateX(450%) skewX(-20deg); }

        .btn-secondary {
            background: rgba(255, 255, 255, 0.045);
            border-color: var(--border);
            color: var(--text-main);
        }
        .btn-secondary:hover:not(:disabled) {
            background: rgba(255, 255, 255, 0.09);
            border-color: var(--border-strong);
            transform: translateY(-1px);
        }
        .btn-danger {
            background: rgba(251, 113, 133, 0.08);
            border-color: rgba(251, 113, 133, 0.22);
            color: #fda4af;
        }
        .btn-danger:hover:not(:disabled) { background: rgba(251, 113, 133, 0.2); border-color: rgba(251, 113, 133, 0.45); color: #fff; transform: translateY(-1px); }
        .btn-sm { padding: 6px 10px; font-size: 12px; border-radius: 10px; }
        .btn-icon { padding: 7px; width: 32px; height: 32px; border-radius: 10px; }
        .nav-btn { padding: 7px 12px; font-size: 12px; border-radius: 11px; }

        /* Dropzone */
        .ticket-dropzone {
            position: relative;
            overflow: hidden;
            border: 1.5px dashed rgba(56, 189, 248, 0.3);
            background: linear-gradient(135deg, rgba(56, 189, 248, 0.05), rgba(99, 102, 241, 0.05));
            border-radius: var(--radius-md);
            padding: 16px 18px;
            cursor: pointer;
            margin-bottom: 14px;
            flex-shrink: 0;
            display: flex;
            flex-direction: row;
            align-items: center;
            gap: 14px;
            text-align: left;
            transition: all 0.3s var(--ease-out);
        }
        .ticket-dropzone:hover, .ticket-dropzone.dragover {
            border-color: rgba(125, 211, 252, 0.75);
            border-style: solid;
            background: linear-gradient(135deg, rgba(56, 189, 248, 0.13), rgba(99, 102, 241, 0.12));
            transform: translateY(-2px);
            box-shadow: 0 12px 30px -12px rgba(56, 189, 248, 0.35);
        }
        .ticket-dropzone.dragover { transform: scale(1.015); }
        .ticket-icon-box {
            width: 44px; height: 44px; flex-shrink: 0;
            border-radius: 13px;
            display: grid; place-items: center;
            background: rgba(56, 189, 248, 0.12);
            border: 1px solid rgba(56, 189, 248, 0.22);
            color: #7dd3fc;
            transition: transform 0.35s var(--ease-spring);
        }
        .ticket-dropzone:hover .ticket-icon-box { transform: translateY(-3px) rotate(-5deg); }
        .ticket-icon-box svg { width: 22px; height: 22px; }
        .ticket-text { display: flex; flex-direction: column; gap: 4px; }
        .ticket-title { font-size: 13.5px; font-weight: 700; color: var(--text-main); }
        .ticket-sub { font-size: 12px; color: var(--text-muted); line-height: 1.45; }

        /* Lists */
        .scroll-list {
            flex: 1;
            min-height: 0;
            overflow-y: auto;
            overflow-x: hidden;
            display: flex;
            flex-direction: column;
            gap: 9px;
            padding-right: 5px;
            scroll-behavior: smooth;
        }
        .scroll-list::-webkit-scrollbar { width: 5px; }
        .scroll-list::-webkit-scrollbar-track { background: transparent; }
        .scroll-list::-webkit-scrollbar-thumb { background: rgba(255, 255, 255, 0.12); border-radius: 99px; }
        .scroll-list::-webkit-scrollbar-thumb:hover { background: rgba(255, 255, 255, 0.22); }

        @keyframes rowIn {
            from { opacity: 0; transform: translateY(10px) scale(0.99); }
            to { opacity: 1; transform: translateY(0) scale(1); }
        }
        .list-row {
            display: flex;
            align-items: center;
            justify-content: space-between;
            background: linear-gradient(135deg, rgba(255, 255, 255, 0.04), rgba(255, 255, 255, 0.018));
            border: 1px solid rgba(255, 255, 255, 0.065);
            padding: 8px 12px;
            border-radius: var(--radius-md);
            gap: 12px;
            transition: background 0.25s ease, border-color 0.25s ease, transform 0.3s var(--ease-spring), box-shadow 0.3s ease;
            animation: rowIn 0.42s var(--ease-out) both;
            animation-delay: calc(min(var(--row-index, 0), 12) * 28ms);
        }
        .list-row:hover {
            background: linear-gradient(135deg, rgba(56, 189, 248, 0.075), rgba(255, 255, 255, 0.035));
            border-color: rgba(125, 211, 252, 0.22);
            transform: translateX(3px);
            box-shadow: 0 8px 24px -14px rgba(0, 0, 0, 0.7);
        }
        .row-main { display: flex; align-items: center; gap: 12px; overflow: hidden; flex: 1; min-width: 0; }
        .game-art-box {
            width: 96px; height: 45px; min-width: 96px;
            border-radius: 10px; overflow: hidden;
            background: linear-gradient(135deg, rgba(56, 189, 248, 0.12), rgba(99, 102, 241, 0.1));
            display: flex; align-items: center; justify-content: center;
            flex-shrink: 0; border: 1px solid rgba(255, 255, 255, 0.07);
            color: rgba(186, 230, 253, 0.6);
            position: relative;
        }
        .game-art-box.small { width: 88px; height: 40px; min-width: 88px; border-radius: 10px; }
        .game-art-box svg { width: 20px; height: 20px; opacity: 0.65; }
        .game-art { width: 100%; height: 100%; object-fit: cover; display: block; opacity: 0; transition: opacity 0.4s ease; }
        .game-art.loaded { opacity: 1; }
        .row-text { display: flex; flex-direction: column; overflow: hidden; gap: 4px; min-width: 0; }
        .row-title { font-size: 13.5px; font-weight: 600; white-space: nowrap; overflow: hidden; text-overflow: ellipsis; color: var(--text-main); letter-spacing: -0.01em; }
        .row-desc { font-size: 11.5px; color: var(--text-muted); display: flex; align-items: center; gap: 7px; font-family: var(--font-mono); flex-wrap: wrap; }
        .status-badge {
            font-family: var(--font-sans); font-size: 10.5px; font-weight: 600;
            padding: 1px 7px; border-radius: 999px;
            background: var(--success-soft); color: var(--success); border: 1px solid rgba(52, 211, 153, 0.22);
        }
        .status-badge.off { background: rgba(255, 255, 255, 0.05); color: var(--text-sub); border-color: var(--border); }
        .btn-group { display: flex; gap: 6px; align-items: center; flex-shrink: 0; flex-wrap: wrap; justify-content: flex-end; }

        .empty-placeholder {
            text-align: center; color: var(--text-sub); padding: 42px 16px; font-size: 12.5px; line-height: 1.6;
            display: flex; flex-direction: column; align-items: center; gap: 10px;
        }
        .empty-orb {
            width: 46px; height: 46px; border-radius: 16px;
            background: radial-gradient(circle at 30% 30%, rgba(125, 211, 252, 0.22), rgba(99, 102, 241, 0.08));
            border: 1px solid rgba(125, 211, 252, 0.18);
            display: grid; place-items: center; color: #7dd3fc;
        }
        .empty-orb svg { width: 22px; height: 22px; }
        .skeleton-row { height: 68px; border-radius: var(--radius-md); background: linear-gradient(90deg, rgba(255,255,255,0.03), rgba(255,255,255,0.07), rgba(255,255,255,0.03)); background-size: 200% 100%; animation: shimmer 1.4s linear infinite; }
        @keyframes shimmer { to { background-position: -200% 0; } }

        /* Switch */
        .switch-label { display: flex; align-items: center; gap: 12px; cursor: pointer; font-weight: 600; font-size: 13px; user-select: none; }
        .switch-label input { position: absolute; opacity: 0; width: 0; height: 0; }
        .switch-track {
            width: 40px; height: 23px; border-radius: 999px; flex-shrink: 0;
            background: rgba(255, 255, 255, 0.1); border: 1px solid var(--border-strong);
            position: relative; transition: background 0.3s ease, border-color 0.3s ease, box-shadow 0.3s ease;
        }
        .switch-track::after {
            content: ""; position: absolute; top: 2px; left: 2px; width: 17px; height: 17px; border-radius: 50%;
            background: #cbd5e1; transition: transform 0.35s var(--ease-spring), background 0.25s ease;
            box-shadow: 0 2px 6px rgba(0,0,0,0.4);
        }
        .switch-label input:checked + .switch-track { background: linear-gradient(135deg, #38bdf8, #6366f1); border-color: rgba(125, 211, 252, 0.5); box-shadow: 0 0 18px rgba(56, 189, 248, 0.35); }
        .switch-label input:checked + .switch-track::after { transform: translateX(17px); background: #fff; }
        .switch-label input:focus-visible + .switch-track { outline: 2px solid var(--primary); outline-offset: 2px; }
        .field-label { color: var(--text-muted); display: block; margin-bottom: 6px; font-size: 12px; font-weight: 500; }
        .modal-input { width: 100%; }

        /* Modals with liquid glass & spring entrance */
        .modal-mask {
            position: fixed; inset: 0;
            /* No backdrop-filter on the full-screen mask: fading in a blurred
               full-screen layer forces a full-viewport CPU Gaussian blur per frame. */
            background: rgba(5, 10, 20, 0.72);
            display: none; align-items: center; justify-content: center;
            z-index: 1000; padding: 20px;
        }
        .modal-mask.open { display: flex; animation: fadeIn 0.18s ease-out both; }
        @keyframes fadeIn { from { opacity: 0; } to { opacity: 1; } }
        @keyframes modalPop {
            from { opacity: 0; transform: translateY(8px); }
            to { opacity: 1; transform: translateY(0); }
        }
        .modal-box {
            background: linear-gradient(155deg, rgba(26, 37, 61, 0.97), rgba(12, 19, 33, 0.98));
            border: 1px solid rgba(255, 255, 255, 0.12);
            border-radius: 26px;
            width: 100%; max-width: 640px; max-height: 88dvh;
            overflow: hidden; display: flex; flex-direction: column; position: relative;
            box-shadow: 0 32px 90px -20px rgba(0, 0, 0, 0.85), 0 1px 0 rgba(255, 255, 255, 0.08) inset;
            animation: modalPop 0.2s cubic-bezier(0.16, 1, 0.3, 1) both;
        }
        .modal-banner { position: relative; width: 100%; height: 215px; background: linear-gradient(135deg, #0f172a, #1e293b); flex-shrink: 0; overflow: hidden; }
        .modal-banner::after { content: ""; position: absolute; inset: 0; background: linear-gradient(to top, rgba(15, 23, 42, 0.92), transparent 48%); pointer-events: none; }
        .modal-hero { width: 100%; height: 100%; object-fit: cover; object-position: center 30%; }
        .modal-close-btn {
            position: absolute; top: 14px; right: 14px; z-index: 50;
            background: rgba(16, 24, 40, 0.95);
            color: #fff; border-radius: 50%; width: 34px; height: 34px; padding: 0;
            display: flex; align-items: center; justify-content: center;
            cursor: pointer; border: 1px solid rgba(255, 255, 255, 0.18); font-size: 14px;
        }
        .modal-close-btn:hover { background: rgba(251, 113, 133, 0.85); border-color: rgba(251, 113, 133, 0.6); transform: rotate(90deg); }
        .modal-header {
            display: flex; justify-content: space-between; align-items: center; gap: 12px;
            padding: 18px 24px; border-bottom: 1px solid var(--border); flex-shrink: 0;
        }
        .modal-header h3 { font-size: 16px; font-weight: 700; display: flex; align-items: center; gap: 9px; }
        .modal-body { padding: 20px 24px; display: flex; flex-direction: column; gap: 15px; overflow-y: auto; }
        .dlc-chip-list { display: flex; flex-wrap: wrap; gap: 6px; max-height: 150px; overflow-y: auto; padding: 10px; background: rgba(6, 11, 22, 0.5); border: 1px solid var(--border); border-radius: var(--radius-sm); }
        .dlc-chip { background: rgba(255, 255, 255, 0.05); border: 1px solid var(--border); padding: 4px 9px; border-radius: 8px; font-size: 11.5px; display: flex; align-items: center; gap: 7px; }
        .modal-meta-row { display: flex; align-items: center; gap: 8px; margin-top: 4px; flex-wrap: wrap; }
        .form-grid-2 { display: grid; grid-template-columns: 1fr 1fr; gap: 12px; }
        .feedback-box { font-size: 12px; min-height: 18px; }

        /* Toast notifications */
        .toast-stack {
            position: fixed; top: 20px; right: 22px; z-index: 2000;
            display: flex; flex-direction: column; gap: 10px; pointer-events: none;
            max-width: min(400px, calc(100vw - 40px));
        }
        .toast {
            pointer-events: auto;
            background: linear-gradient(145deg, rgba(25, 36, 58, 0.88), rgba(13, 21, 37, 0.92));
            /* no backdrop-filter: avoids re-blurring during toast motion */
            border: 1px solid var(--border-strong); border-left: 3px solid var(--primary);
            border-radius: 14px; padding: 12px 15px; font-size: 12.5px; color: var(--text-main);
            line-height: 1.5; white-space: pre-line;
            box-shadow: 0 16px 40px -12px rgba(0, 0, 0, 0.7);
            display: flex; align-items: flex-start; gap: 10px;
            animation: toastIn 0.45s var(--ease-spring) both;
        }
        .toast.success { border-left-color: var(--success); }
        .toast.error { border-left-color: var(--danger); }
        .toast.leaving { animation: toastOut 0.3s ease forwards; }
        @keyframes toastIn { from { opacity: 0; transform: translateX(40px) scale(0.95); } to { opacity: 1; transform: translateX(0) scale(1); } }
        @keyframes toastOut { to { opacity: 0; transform: translateX(30px) scale(0.96); } }

        @media (max-width: 1180px) {
            .brand-sub { display: none; }
            .core-panel { flex-wrap: wrap; gap: 12px; }
            .core-info { flex: 1 1 100%; }
            .core-controls { flex: 1 1 100%; }
        }
        @media (max-width: 980px) {
            html, body { overflow: auto; }
            .app-layout { height: auto; min-height: 100dvh; overflow: visible; padding: 14px; }
            .navbar { flex-wrap: wrap; }
            .status-indicators { width: 100%; justify-content: flex-start; }
            .nav-sep { display: none; }
            .workspace { grid-template-columns: 1fr; flex: none; }
            .panel-card { height: auto; min-height: 420px; max-height: 70dvh; }
        }
        @media (max-width: 640px) {
            .form-grid-2 { grid-template-columns: 1fr; }
            .search-bar { flex-wrap: wrap; }
            .search-bar select { width: 100%; }
            .panel-card { padding: 16px; }
            .ticket-dropzone { flex-direction: column; text-align: center; }
            .header-tools input { width: 105px !important; }
            .list-row { flex-wrap: wrap; }
            .btn-group { width: 100%; justify-content: flex-start; }
        }
        .key-badge {
            display: inline-flex; align-items: center; gap: 4px;
            font-size: 10.5px; font-weight: 600; line-height: 1;
            padding: 4px 8px; border-radius: 999px;
            border: 1px solid rgba(148, 163, 184, 0.2);
            background: rgba(148, 163, 184, 0.1); color: var(--text-muted);
            white-space: nowrap; vertical-align: middle;
        }
        .key-badge.has-key {
            color: #34d399; background: rgba(52, 211, 153, 0.12);
            border-color: rgba(52, 211, 153, 0.3);
        }
        .key-badge.partial {
            color: #fbbf24; background: rgba(251, 191, 36, 0.12);
            border-color: rgba(251, 191, 36, 0.3);
        }
        .status-pill.clickable { cursor: pointer; transition: border-color .2s, background .2s; }
        .status-pill.clickable:hover { border-color: rgba(125, 211, 252, 0.5); background: rgba(56, 189, 248, 0.12); }

        .key-paste-area {
            width: 100%; min-height: 130px; resize: vertical;
            padding: 11px 13px; border-radius: 12px;
            background: rgba(15, 23, 42, 0.62);
            border: 1px solid rgba(148, 163, 184, 0.22);
            color: var(--text-main, #e2e8f0); font-family: ui-monospace, SFMono-Regular, Consolas, monospace;
            font-size: 12px; line-height: 1.6; outline: none;
            transition: border-color .2s, box-shadow .2s;
        }
        .key-paste-area:focus { border-color: rgba(56, 189, 248, 0.65); box-shadow: 0 0 0 3px rgba(56, 189, 248, 0.12); }
        .key-preview-list {
            display: flex; flex-direction: column; gap: 6px;
            max-height: 250px; overflow-y: auto; margin-top: 12px; padding-right: 4px;
        }
        .key-preview-item {
            display: flex; flex-direction: column; gap: 3px;
            padding: 8px 11px; border-radius: 10px; font-size: 11.5px;
            background: rgba(15, 23, 42, 0.48); border: 1px solid rgba(148, 163, 184, 0.14);
        }
        .key-preview-item.new { border-color: rgba(52, 211, 153, 0.35); }
        .key-preview-item.conflict { border-color: rgba(251, 191, 36, 0.45); }
        .key-preview-item.invalid { opacity: 0.65; }
        .key-mono { font-family: ui-monospace, SFMono-Regular, Consolas, monospace; word-break: break-all; }
        .key-summary-chips { display: flex; flex-wrap: wrap; gap: 7px; margin-top: 10px; font-size: 11.5px; }

        @media (prefers-reduced-motion: reduce) {
            *, *::before, *::after { animation-duration: 0.01ms !important; animation-iteration-count: 1 !important; transition-duration: 0.01ms !important; scroll-behavior: auto !important; }
        }
    </style>
</head>
<body>
    <div class="aurora-bg" aria-hidden="true">
        <div class="orb orb-1"></div>
        <div class="orb orb-2"></div>
        <div class="orb orb-3"></div>
    </div>

    <div class="app-layout">
        <!-- Navigation Header -->
        <header class="navbar glass">
            <div class="brand">
                <div class="brand-icon">
                    <svg viewBox="0 0 24 24" fill="none" stroke="#7dd3fc" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M6 11h4m-2-2v4m7-2h.01M17 13h.01"/><path d="M17.3 5H6.7a4.5 4.5 0 0 0-4.4 3.6l-1 5.7A2.6 2.6 0 0 0 5.6 17l2.2-2.2h8.4l2.2 2.2a2.6 2.6 0 0 0 4.3-2.7l-1-5.7A4.5 4.5 0 0 0 17.3 5Z"/></svg>
                </div>
                <div class="brand-title-group">
                    <span class="brand-name">OmniSteam</span>
                    <span class="brand-sub">Liquid Glass Control</span>
                </div>
                <span class="version-chip">v{{VERSION}}</span>
            </div>
            <div class="status-indicators">
                <button class="btn-secondary nav-btn" id="langToggleBtn" onclick="toggleLanguage()">🌐 EN</button>
                <button class="btn-secondary nav-btn" onclick="openKeyModal()" title="Depot Key Toolbox">
                    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 2l-2 2m-7.61 7.61a5.5 5.5 0 1 1-7.778 7.778 5.5 5.5 0 0 1 7.777-7.777zm0 0L15.5 7.5m0 0l3 3L22 7l-3-3m-3.5 3.5L19 4"/></svg>
                    <span data-i18n="keyToolBtn">Key 工具箱</span>
                </button>
                <button class="btn-secondary nav-btn" onclick="openCloudModal()">
                    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M17.5 19H9a7 7 0 1 1 6.71-9h1.79a4.5 4.5 0 1 1 0 9Z"/></svg>
                    <span data-i18n="cloudBtn">云存档设置</span>
                </button>
                <button class="btn-secondary nav-btn" onclick="openDoctorModal()">
                    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M22 12h-4l-3 9L9 3l-3 9H2"/></svg>
                    <span data-i18n="doctorBtn">系统自检</span>
                </button>
                <button class="btn-secondary nav-btn" onclick="openSettingsModal()" title="Settings" aria-label="Settings">
                    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="3"/><path d="M19.4 15a1.65 1.65 0 0 0 .33 1.82l.06.06a2 2 0 1 1-2.83 2.83l-.06-.06a1.65 1.65 0 0 0-1.82-.33 1.65 1.65 0 0 0-1 1.51V21a2 2 0 1 1-4 0v-.09A1.65 1.65 0 0 0 9 19.4a1.65 1.65 0 0 0-1.82.33l-.06.06a2 2 0 1 1-2.83-2.83l.06-.06A1.65 1.65 0 0 0 4.68 15a1.65 1.65 0 0 0-1.51-1H3a2 2 0 1 1 0-4h.09A1.65 1.65 0 0 0 4.6 9a1.65 1.65 0 0 0-.33-1.82l-.06-.06a2 2 0 1 1 2.83-2.83l.06.06A1.65 1.65 0 0 0 9 4.68a1.65 1.65 0 0 0 1-1.51V3a2 2 0 1 1 4 0v.09a1.65 1.65 0 0 0 1 1.51 1.65 1.65 0 0 0 1.82-.33l.06-.06a2 2 0 1 1 2.83 2.83l-.06.06A1.65 1.65 0 0 0 19.4 9a1.65 1.65 0 0 0 1.51 1H21a2 2 0 1 1 0 4h-.09a1.65 1.65 0 0 0-1.51 1Z"/></svg>
                    <span data-i18n="settingsBtn" class="settings-label">设置</span>
                </button>
                <div class="nav-sep"></div>
                <div class="status-pill" id="steamStatusPill">
                    <span id="steamDot" class="dot"></span>
                    <span id="steamStatusText">Steam: ...</span>
                </div>
                <div class="status-pill clickable" onclick="openKeyModal()" title="点击查询 / 合并 Depot Keys" data-i18n-title="depotKeyPillTitle">
                    <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><circle cx="7.5" cy="15.5" r="5.5"/><path d="m21 2-9.6 9.6M15.5 7.5l3 3L22 7l-3-3"/></svg>
                    <span id="depotKeyStatus">Depot Keys: 0</span>
                </div>
            </div>
        </header>

        <!-- Core Engine Status & Deployment Panel -->
        <section class="core-panel glass">
            <div class="core-info">
                <div class="core-header">
                    <span id="coreStatusDot" class="dot"></span>
                    <span id="coreStatusTitle" class="core-title">Core Engine</span>
                    <button class="hook-count-badge" id="hookSummaryBadge" onclick="toggleHookDetails()" style="display:none;">
                        <span id="hookSummaryText">0 Hooks</span>
                        <span class="chevron">▾</span>
                    </button>
                    <span id="coreTargetInfo" class="core-target"></span>
                </div>
                <div class="hook-tag-row" id="hookTagRow">
                    <div class="hook-tag-inner" id="hookPills"></div>
                </div>
            </div>
            <div class="core-controls">
                <select id="channelSelect" aria-label="Core Channel">
                    <option value="release">Release (正式版)</option>
                </select>
                <button class="btn-primary" id="btnInstallCore" onclick="installCore()">
                    <span data-i18n="btnInstall">一键安装/更新 Core</span>
                </button>
                <button class="btn-secondary" id="btnUninstallCore" onclick="uninstallCore()" data-i18n="btnUninstall">卸载</button>
                <button class="btn-secondary" id="btnLaunchSteam" onclick="launchSteam()" style="display:none;">
                    <svg viewBox="0 0 24 24" fill="currentColor"><path d="M8 5v14l11-7z"/></svg>
                    <span data-i18n="btnLaunchSteam">启动 Steam（带注入）</span>
                </button>
            </div>
        </section>

        <!-- Workspace -->
        <main class="workspace">
            <!-- Left: Game Search & Unlock Panel -->
            <section class="panel-card glass">
                <div class="panel-header">
                    <span class="panel-title">
                        <span class="panel-title-icon"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><circle cx="11" cy="11" r="7"/><path d="m21 21-4.3-4.3"/></svg></span>
                        <span data-i18n="searchTitle">搜索与解锁</span>
                    </span>
                </div>

                <div class="ticket-dropzone" id="ticketDropzone" onclick="document.getElementById('ticketFileInput').click()" role="button" tabindex="0" onkeydown="if(event.key==='Enter'||event.key===' ')document.getElementById('ticketFileInput').click()">
                    <input type="file" id="ticketFileInput" style="display:none" accept=".bin,.txt" onchange="handleTicketSelect(event)">
                    <div class="ticket-icon-box">
                        <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M21 15v4a2 2 0 0 1-2 2H5a2 2 0 0 1-2-2v-4M17 8l-5-5-5 5M12 3v12"/></svg>
                    </div>
                    <div class="ticket-text">
                        <div class="ticket-title" data-i18n="dropzoneTitle">拖入 D 加密授权文件 (appticket.bin / tickets.txt)</div>
                        <div class="ticket-sub" data-i18n="dropzoneSub">自动识别 AppID 并匹配 Depot 解密 Key 生成脚本</div>
                    </div>
                </div>

                <div class="search-bar">
                    <select id="regionSelect" title="Steam Store Region">
                        <option value="US" selected>🌐 Global (US)</option>
                        <option value="HK">Hong Kong (HK)</option>
                        <option value="CN">China (CN)</option>
                    </select>
                    <input type="text" id="queryInput" placeholder="输入游戏名称或 AppID..." onkeydown="handleSearchKey(event)">
                    <button class="btn-primary" id="searchBtn" onclick="searchGames()" style="min-width:86px;">
                        <span data-i18n="btnSearch">搜索</span>
                    </button>
                </div>

                <div id="searchResults" class="scroll-list">
                    <div class="empty-placeholder">
                        <div class="empty-orb"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><circle cx="11" cy="11" r="7"/><path d="m21 21-4.3-4.3"/></svg></div>
                        <span data-i18n="emptySearch">输入游戏名称或 AppID 开始在线检索</span>
                    </div>
                </div>
            </section>

            <!-- Right: Installed Scripts Panel -->
            <section class="panel-card glass">
                <div class="panel-header">
                    <span class="panel-title">
                        <span class="panel-title-icon"><svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M14 2H6a2 2 0 0 0-2 2v16a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2V8z"/><path d="M14 2v6h6M16 13H8M16 17H8"/></svg></span>
                        <span data-i18n="scriptsTitle">已安装脚本</span>
                        <span class="count-badge" id="scriptCount">0</span>
                    </span>
                    <div class="header-tools">
                        <input type="text" id="scriptFilterInput" placeholder="过滤脚本..." style="width:130px; padding:7px 11px; font-size:12px;" oninput="filterScripts()">
                        <button class="btn-secondary btn-icon" onclick="loadScripts()" title="Refresh" aria-label="Refresh">
                            <svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M21 12a9 9 0 1 1-2.64-6.36M21 3v6h-6"/></svg>
                        </button>
                    </div>
                </div>

                <div id="scriptList" class="scroll-list">
                    <div class="empty-placeholder" data-i18n="emptyScripts">正在读取脚本目录...</div>
                </div>
            </section>
        </main>
    </div>

    <!-- Game Details Modal -->
    <div class="modal-mask" id="gameModal" onclick="if(event.target===this)closeModal()">
        <div class="modal-box glass">
            <div class="modal-banner">
                <button class="modal-close-btn" onclick="closeModal()" title="Close">✕</button>
                <img id="modalCover" class="modal-hero" src="" alt="Cover">
            </div>
            <div class="modal-body">
                <div style="display:flex; justify-content:space-between; align-items:flex-start; gap:16px; flex-wrap:wrap;">
                    <div style="display:flex; flex-direction:column; gap:4px; min-width:0;">
                        <h2 id="modalTitle" style="font-size:19px; font-weight:800; letter-spacing:-0.02em;">Game Details</h2>
                        <div class="modal-meta-row">
                            <span id="modalAppId" class="status-pill" style="padding:3px 10px; font-size:11px; color:var(--primary);">AppID: -</span>
                            <span id="modalKeyBadge" class="key-badge" style="display:none;"></span>
                            <a id="btnSteamDb" href="#" target="_blank" rel="noopener" class="btn btn-secondary btn-sm">📊 SteamDB</a>
                            <a id="btnSteamStore" href="#" target="_blank" rel="noopener" class="btn btn-secondary btn-sm">🛍️ Store</a>
                        </div>
                    </div>
                    <div style="display:flex; gap:8px; align-items:center;"><button class="btn-secondary" id="modalSearchLibBtn" style="padding:9px 12px; font-size:12px;" onclick="searchGameInLuaLibrary()">🔍 <span data-i18n="searchInLibBtn">搜宝库 Lua</span></button><button class="btn-primary" id="modalUnlockBtn" style="padding:10px 18px;"><span data-i18n="btnUnlock">一键解锁</span></button></div>
                </div>
                <p id="modalDesc" style="font-size:12.5px; color:var(--text-muted); line-height:1.65; max-height:96px; overflow-y:auto;"></p>
                <div>
                    <h4 style="font-size:13px; font-weight:600; margin-bottom:8px;">📦 <span data-i18n="dlcTitle">包含的 DLC</span> (<span id="modalDlcCount">0</span>)</h4>
                    <div id="modalDlcList" class="dlc-chip-list">
                        <div class="empty-placeholder" style="padding:10px;">未包含独立 DLC</div>
                    </div>
                </div>
            </div>
        </div>
    </div>

    <!-- Depot Key Toolbox Modal -->
    <div class="modal-mask" id="keyModal" onclick="if(event.target===this)closeKeyModal()">
        <div class="modal-box glass" style="max-width:720px;">
            <div class="modal-header" style="display:flex;justify-content:space-between;align-items:center; padding-bottom:8px;">
                <h3 style="margin:0;">🔑 <span data-i18n="keyModalTitle">Depot Key 查询与合并</span></h3>
                <button class="modal-close-btn" style="position:static;" onclick="closeKeyModal()">✕</button>
            </div>
            <div style="padding: 0 20px 20px 20px;">
                <div class="key-tabs" style="display:flex; gap:8px; margin-bottom:12px; border-bottom:1px solid rgba(148,163,184,0.15); padding-bottom:10px;">
                    <button class="btn-primary btn-sm" id="keyTabLocalBtn" onclick="switchKeyTab('local')">📥 <span data-i18n="keyTabLocal">本地导入 / 粘贴</span></button>
                    <button class="btn-secondary btn-sm" id="keyTabOnlineBtn" onclick="switchKeyTab('online')">🌐 <span data-i18n="keyTabOnline">在线 Lua 宝库</span></button>
                </div>

                <!-- Tab 1: Local Paste & .lua File Import -->
                <div id="keyTabLocalPane">
                    <div style="display:flex; justify-content:space-between; align-items:center; gap:10px; margin-bottom:8px;">
                        <p style="font-size:11.5px; color:var(--text-muted); line-height:1.5; margin:0;" data-i18n="keyModalDesc">
                            支持粘贴「DepotID: Key」或 addappid(...) 代码，也可直接拖入或选择下载好的 .lua 文件。
                        </p>
                        <button class="btn-secondary btn-sm" onclick="document.getElementById('keyLuaFileInput').click()" style="white-space:nowrap;" data-i18n="keyPickLuaBtn">选择 .lua 文件</button>
                        <input type="file" id="keyLuaFileInput" accept=".lua,.txt,.vdf" multiple style="display:none" onchange="handleKeyLuaFiles(this.files)">
                    </div>
                    <div id="keyDropHint" style="border:1px dashed rgba(125,211,252,0.25); border-radius:12px;">
                        <textarea id="keyPasteInput" class="key-paste-area" spellcheck="false" placeholder="12345678: 0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef&#10;addappid(87654321, 1, &quot;...64位hex密钥...&quot;)"></textarea>
                    </div>
                    <div style="display:flex; justify-content:space-between; align-items:center; gap:10px; flex-wrap:wrap; margin-top:10px;">
                        <label style="font-size:12px; color:var(--text-muted); display:flex; align-items:center; gap:6px; cursor:pointer;">
                            <input type="checkbox" id="keyOverwriteChk"> <span data-i18n="keyOverwriteLabel">覆盖库中已有的不同 Key（默认不覆盖）</span>
                        </label>
                        <div style="display:flex; gap:8px;">
                            <button class="btn-secondary btn-sm" id="keyCheckBtn" onclick="checkPastedKeys()" data-i18n="keyCheckBtn">1. 检查库内状态</button>
                            <button class="btn-primary btn-sm" id="keyMergeBtn" onclick="mergePastedKeys()" disabled>2. 合并新 Key</button>
                        </div>
                    </div>
                    <div id="keySummaryChips" class="key-summary-chips"></div>
                    <div id="keyPreviewList" class="key-preview-list"></div>
                </div>

                <!-- Tab 2: Online Lua Library (PanTools 争渡宝库) -->
                <div id="keyTabOnlinePane" style="display:none;">
                    <div style="display:flex; align-items:center; gap:6px; margin-bottom:8px;">
                        <input type="text" id="pantoolsUserInput" class="key-paste-area" style="min-height:0; padding:5px 9px; font-size:11.5px; width:138px; flex-shrink:0;" value="u_Elx65wZv" title="PanTools 用户 ID（默认争渡宝库 u_Elx65wZv）">
                        <input type="text" id="pantoolsQueryInput" class="key-paste-area" style="min-height:0; padding:6px 10px; font-size:12px;" placeholder="输入 AppID 最准（如 3920610）或游戏中文名..." onkeydown="if(event.key==='Enter')searchPantools()">
                        <button class="btn-primary btn-sm" id="pantoolsSearchBtn" onclick="searchPantools()" data-i18n="pantoolsSearchBtn" style="white-space:nowrap;">搜索宝库</button>
                    </div>
                    <div style="font-size:11px; color:var(--text-muted); line-height:1.55; margin-bottom:10px;" data-i18n="pantoolsTip">
                        夸克限制未登录自动下载，获取链接后在浏览器/夸克客户端下载几 KB 的 .lua，再拖回「本地导入」即可自动合并。
                    </div>
                    <div id="pantoolsBreadcrumb" style="display:none; align-items:center; gap:8px; margin-bottom:8px;">
                        <button class="btn-secondary btn-sm" onclick="backToPantoolsResults()" data-i18n="pantoolsBackBtn">← 返回搜索结果</button>
                        <span style="font-size:11.5px; color:var(--text-muted);" data-i18n="pantoolsFolderHint">文件夹内容（点击 .lua 右侧按钮获取链接）</span>
                    </div>
                    <div id="pantoolsResultsList" class="key-preview-list" style="max-height:300px; min-height:90px;">
                        <div class="empty-placeholder" style="padding:16px; font-size:12px;" data-i18n="pantoolsEmptyHint">输入游戏 AppID（推荐）或中文名开始搜索，也可在左侧游戏详情里一键查宝库。</div>
                    </div>
                    <div id="pantoolsShareResult" style="margin-top:10px;"></div>
                </div>
            </div>
        </div>
    </div>

    <!-- WebDAV Cloud Save Modal -->
    <div class="modal-mask" id="cloudModal" onclick="if(event.target===this)closeCloudModal()">
        <div class="modal-box" style="max-width:540px;">
            <div class="modal-header">
                <h3 data-i18n="cloudTitle">WebDAV 云存档设置</h3>
                <button class="modal-close-btn" style="position:static;" onclick="closeCloudModal()">✕</button>
            </div>
            <div class="modal-body">
                <label class="switch-label">
                    <input type="checkbox" id="cloudEnabled">
                    <span class="switch-track"></span>
                    <span data-i18n="cloudEnable">启用 WebDAV 多端云存档同步</span>
                </label>
                <div>
                    <label class="field-label" data-i18n="cloudUrl">WebDAV 服务器 URL (例如坚果云 / Alist / Nextcloud)</label>
                    <input type="text" class="modal-input" id="webdavUrl" placeholder="https://dav.jianguoyun.com/dav/">
                </div>
                <div class="form-grid-2">
                    <div>
                        <label class="field-label" data-i18n="cloudUser">用户名 / 账号 (Username)</label>
                        <input type="text" class="modal-input" id="webdavUser" placeholder="user@example.com">
                    </div>
                    <div>
                        <label class="field-label" data-i18n="cloudPass">应用授权密码 / Token</label>
                        <input type="password" class="modal-input" id="webdavPass" placeholder="••••••••">
                    </div>
                </div>
                <div>
                    <label class="field-label" data-i18n="cloudRoot">云端存档存放根目录</label>
                    <input type="text" class="modal-input" id="webdavRoot" placeholder="OmniSteam_Saves">
                </div>
                <div id="cloudTestMsg" class="feedback-box"></div>
                <div style="border-top:1px solid var(--border); padding-top:14px;">
                    <div style="display:flex; justify-content:space-between; align-items:center; margin-bottom:10px;">
                        <span style="font-size:12.5px; font-weight:600; color:var(--text-muted);" data-i18n="cloudHistoryTitle">最近同步记录</span>
                        <button class="btn-secondary btn-sm" onclick="loadCloudStatus()" data-i18n="btnRefresh">刷新</button>
                    </div>
                    <div id="cloudStatusList" style="display:flex; flex-direction:column; gap:7px; max-height:160px; overflow-y:auto;">
                        <div class="empty-placeholder" style="padding:14px 0; font-size:12px;" data-i18n="cloudHistoryEmpty">暂无同步记录</div>
                    </div>
                </div>
                <div style="display:flex; justify-content:flex-end; gap:10px; margin-top:4px;">
                    <button class="btn-secondary" id="btnTestCloud" onclick="testCloudConnection()"><span data-i18n="btnTest">测试连接</span></button>
                    <button class="btn-primary" onclick="saveCloudConfig()"><span data-i18n="btnSave">保存配置</span></button>
                </div>
            </div>
        </div>
    </div>

    <!-- Doctor System Diagnostics Modal -->
    <div class="modal-mask" id="doctorModal" onclick="if(event.target===this)closeDoctorModal()">
        <div class="modal-box" style="max-width:600px;">
            <div class="modal-header">
                <h3 data-i18n="doctorTitle">系统自检 (Doctor)</h3>
                <button class="modal-close-btn" style="position:static;" onclick="closeDoctorModal()">✕</button>
            </div>
            <div class="modal-body" style="gap:12px;">
                <div id="doctorSummary" style="display:flex; gap:10px; align-items:center; font-size:13px; flex-wrap:wrap;"></div>
                <div id="doctorList" style="display:flex; flex-direction:column; gap:8px; max-height:52dvh; overflow-y:auto; padding-right:4px;"></div>
                <div style="display:flex; justify-content:flex-end; margin-top:4px;">
                    <button class="btn-primary" id="btnRerunDoctor" onclick="runDoctor()"><span data-i18n="btnRerunDoctor">重新检测</span></button>
                </div>
            </div>
        </div>
    </div>

    <!-- General Settings Modal -->
    <div class="modal-mask" id="settingsModal" onclick="if(event.target===this)closeSettingsModal()">
        <div class="modal-box" style="max-width:460px;">
            <div class="modal-header">
                <h3 data-i18n="settingsTitle">设置</h3>
                <button class="modal-close-btn" style="position:static;" onclick="closeSettingsModal()">✕</button>
            </div>
            <div class="modal-body" style="gap:16px;">
                <label class="switch-label">
                    <input type="checkbox" id="autostartEnabled" onchange="toggleAutostart(this)">
                    <span class="switch-track"></span>
                    <span data-i18n="autostartEnable">开机自动启动后台守护（登录时运行）</span>
                </label>
                <div style="font-size:11.5px; color:var(--text-muted); line-height:1.6;" data-i18n="autostartHint">注册到当前用户的登录启动项（Windows 注册表 Run / Linux autostart），仅启动本地守护进程与仪表盘，不启动 Steam。</div>
                <label class="switch-label">
                    <input type="checkbox" id="settingsCloudEnabled" onchange="toggleCloudSync(this)">
                    <span class="switch-track"></span>
                    <span data-i18n="settingsCloudEnable">启用云存档同步（WebDAV）</span>
                </label>
                <div id="settingsMsg" class="feedback-box"></div>
            </div>
        </div>
    </div>

    <div class="toast-stack" id="toastStack"></div>
    <script>
        // Optional shared-secret gate: attach X-Omni-Token from localStorage and
        // prompt once on 401 (preserved contract).
        (function() {
            const originalFetch = window.fetch.bind(window);
            window.fetch = function(input, init) {
                init = init || {};
                const token = localStorage.getItem('omniToken');
                if (token) {
                    const headers = new Headers(init.headers || (input instanceof Request ? input.headers : undefined));
                    if (!headers.has('X-Omni-Token')) headers.set('X-Omni-Token', token);
                    init.headers = headers;
                }
                return originalFetch(input, init).then(async res => {
                    if (res.status === 401 && !localStorage.getItem('omniTokenAsked')) {
                        localStorage.setItem('omniTokenAsked', '1');
                        let retryRes = res;
                        try {
                            const t = prompt('本服务器已启用访问令牌，请输入 [webui] token:');
                            if (t) {
                                localStorage.setItem('omniToken', t);
                                const retryHeaders = new Headers(init.headers || (input instanceof Request ? input.headers : undefined));
                                retryHeaders.set('X-Omni-Token', t); // MUST overwrite stale token, not skip when present
                                const nextInit = Object.assign({}, init, { headers: retryHeaders });
                                retryRes = await originalFetch(input, nextInit);
                            }
                        } finally {
                            localStorage.removeItem('omniTokenAsked');
                        }
                        return retryRes;
                    }
                    return res;
                });
            };
        })();

        const I18N = {
            zh: {
                langToggle: "🌐 EN",
                cloudBtn: "云存档设置",
                steamOnline: "Steam 运行中",
                steamOffline: "Steam 未运行",
                depotKeys: "Depot Keys",
                coreReady: "Core 引擎已就绪生效",
                coreStandby: "Core 引擎待命（等待 Steam 启动）",
                coreUninstalled: "Core 尚未部署",
                btnInstall: "一键安装/更新 Core",
                btnUninstall: "卸载",
                btnLaunchSteam: "启动 Steam（带注入）",
                searchTitle: "搜索与解锁",
                dropzoneTitle: "拖入 D 加密授权文件 (appticket.bin / tickets.txt)",
                dropzoneSub: "自动识别 AppID 并匹配 Depot 解密 Key 生成脚本",
                searchPlaceholder: "输入游戏名称或 AppID...",
                btnSearch: "搜索",
                searching: "检索中...",
                searchConnecting: "正在连接 Steam 商店 API 检索...",
                searchEmptyResult: "未找到匹配的 Steam 游戏（可尝试切换全球库或港区再次检索）",
                searchFailed: "检索失败，请检查网络连接",
                scriptsTitle: "已安装脚本",
                filterPlaceholder: "过滤脚本...",
                btnRefresh: "刷新",
                emptySearch: "输入游戏名称或 AppID 开始在线检索",
                emptyScripts: "暂未检测到已安装的 .lua 脚本",
                btnUnlock: "一键解锁",
                btnUnlockShort: "解锁",
                btnDetails: "详情",
                dlcTitle: "包含的 DLC",
                noDlc: "未包含独立 DLC",
                detailsLoading: "正在获取详情...",
                detailsRetired: "该应用已被发布者下架；以下信息来自保留的公开元数据。",
                detailsNoDesc: "暂无简介",
                detailsFailed: "获取详情失败，请检查网络连接",
                cloudTitle: "WebDAV 云存档设置",
                cloudEnable: "启用 WebDAV 多端云存档同步",
                cloudUrl: "WebDAV 服务器 URL (例如坚果云 / Alist / Nextcloud)",
                cloudUser: "用户名 / 账号 (Username)",
                cloudPass: "应用授权密码 / Token",
                cloudPassSaved: "已保存（留空保持不变）",
                cloudRoot: "云端存档存放根目录",
                btnTest: "测试连接",
                btnSave: "保存配置",
                btnBackup: "备份",
                btnRestore: "恢复",
                btnLaunch: "启动",
                btnDisable: "停用",
                btnEnable: "启用",
                btnDelete: "删除",
                statusActive: "已启用",
                statusDisabled: "已停用",
                doctorBtn: "系统自检",
                doctorTitle: "系统自检 (Doctor)",
                btnRerunDoctor: "重新检测",
                doctorHealthy: "系统健康",
                doctorAttention: "需要关注",
                doctorRunning: "正在检测...",
                doctorPass: "通过",
                doctorWarn: "警告",
                doctorError: "错误",
                doctorInfo: "信息",
                cloudHistoryTitle: "最近同步记录",
                cloudHistoryEmpty: "暂无同步记录",
                cloudActionBackup: "备份",
                cloudActionRestore: "恢复",
                cloudStatusSuccess: "成功",
                cloudStatusFailed: "失败",
                cloudStatusProgress: "进行中",
                settingsBtn: "设置",
                settingsTitle: "设置",
                autostartEnable: "开机自动启动后台守护（登录时运行）",
                autostartHint: "注册到当前用户的登录启动项（Windows 注册表 Run / Linux autostart），仅启动本地守护进程与仪表盘，不启动 Steam。",
                settingsCloudEnable: "启用云存档同步（WebDAV）",
                settingsSaved: "✅ 已保存",
                settingsFailed: "❌ 保存失败",
                hooksLabel: "Hooks",
                installWorking: "正在部署...",
                launchFailed: "启动请求失败",
                coreInstallOk: "Core 核心已成功安装/更新至 Steam 目录！启动或重启 Steam 即可生效。",
                coreInstallFail: "安装 Core 失败",
                coreUninstallConfirmTitle: "卸载注入核心",
                coreUninstallConfirm: "确定要从 Steam 目录卸载 OmniSteam 注入核心吗？",
                coreUninstallOk: "Core 卸载完成，Steam 已恢复纯净状态。",
                coreUninstallNone: "未检测到需清理的 Core 文件",
                ticketImportOk: "成功解析并入库 D 加密游戏",
                ticketImportFail: "导入失败",
                unlockConfirmTitle: "解锁脚本已生成",
                unlockConfirmMsg: "是否立即在 Steam 中调起安装/启动？",
                unlockLaunchNow: "立即启动",
                unlockLater: "稍后",
                unlockSuccess: "成功为游戏生成并载入解锁脚本",
                unlockFail: "写入解锁脚本失败",
                backupOk: "存档已成功备份",
                backupFail: "备份失败",
                backupHint: "请先在云存档设置中配置有效的 WebDAV 服务器",
                restoreTitle: "从云端恢复存档",
                restoreConfirm: "当前本地存档将被云端历史版本覆盖，确定继续吗？",
                restoreOk: "存档已成功从云端恢复至本地对应目录",
                restoreFail: "恢复失败",
                restoreNoBackup: "未检测到可用的云端备份",
                deleteConfirmTitle: "删除解锁脚本",
                deleteConfirm: "确定要删除此解锁脚本吗？此操作不可撤销。",
                cloudTesting: "正在连接 WebDAV 服务器...",
                cloudTestOk: "✅ WebDAV 连接与鉴权成功！",
                cloudTestFail: "❌ 连接失败",
                cloudSaveOk: "WebDAV 云存档设置保存成功",
                cloudSaveFail: "保存配置失败",
                cancel: "取消",
                confirm: "确定",
                requestError: "请求异常，请检查本地后台服务与网络连接",
                keyToolBtn: "Key 工具箱",
                depotKeyPillTitle: "点击查询 / 合并 Depot Keys",
                keyModalTitle: "Depot Key 查询与合并",
                keyModalDesc: "支持粘贴「DepotID: Key」、空格分隔或 Lua 的 addappid(...) 代码，每行一条。先检查库内是否已收录，确认后再合并到本地叠加层（立即生效，不会被远端每日更新覆盖）。",
                keyOverwriteLabel: "覆盖库中已有的不同 Key（默认不覆盖）",
                keyCheckBtn: "1. 检查库内状态",
                keyMergeBtn: "2. 合并新 Key",
                keyHasKeys: "已收录 Key",
                keyNoKeys: "未收录 Key",
                keyMatchedShort: "库内 Key",
                keyStatusNew: "新增",
                keyStatusSame: "已存在(相同)",
                keyStatusConflict: "冲突(库内不同)",
                keyStatusInvalid: "格式无效",
                keyExistingPrefix: "库内:",
                keyPasteEmpty: "请先粘贴至少一条 Depot Key",
                keyPreviewHint: "请先点击「1. 检查库内状态」预览后再合并",
                keyMergedOk: "合并完成！已立即生效并写入本地叠加层",
                keyMatchedOfficial: "官方 Depot 命中",
                keyTabLocal: "本地导入 / 粘贴",
                keyTabOnline: "在线 Lua 宝库",
                keyPickLuaBtn: "选择 .lua 文件",
                pantoolsSearchBtn: "搜索宝库",
                pantoolsTip: "夸克限制未登录自动下载：点「获取链接」复制链接到浏览器/夸克下载几 KB 的 .lua，再拖回「本地导入」即可自动检查合并。链接有效期 24 小时。",
                pantoolsBackBtn: "← 返回搜索结果",
                pantoolsFolderHint: "文件夹内的 Lua 文件（点右侧按钮获取链接）",
                pantoolsEmptyHint: "输入游戏 AppID（推荐）或中文名开始搜索，也可在左侧游戏详情里一键查宝库。",
                searchInLibBtn: "搜宝库 Lua",
                openLinkBtn: "打开链接",
                copyLinkBtn: "复制链接",
                getLinkBtn: "获取链接",
                viewFolderBtn: "打开目录"
            },
            en: {
                langToggle: "🌐 中文",
                cloudBtn: "Cloud Saves",
                steamOnline: "Steam Online",
                steamOffline: "Steam Offline",
                depotKeys: "Depot Keys",
                coreReady: "Core Engine: Ready & Active",
                coreStandby: "Core Engine: Standby (Waiting for Steam)",
                coreUninstalled: "Core Engine: Not Installed",
                btnInstall: "Install / Update Core",
                btnUninstall: "Uninstall",
                btnLaunchSteam: "Launch Steam (Injected)",
                searchTitle: "Search & Unlock",
                dropzoneTitle: "Drop Denuvo Ticket (appticket.bin / tickets.txt)",
                dropzoneSub: "Auto detect AppID and match Depot Decryption Keys",
                searchPlaceholder: "Enter game title or AppID...",
                btnSearch: "Search",
                searching: "Searching...",
                searchConnecting: "Connecting to Steam Store API...",
                searchEmptyResult: "No matching Steam games found. Try another region filter.",
                searchFailed: "Search failed. Please check your network connection.",
                scriptsTitle: "Installed Scripts",
                filterPlaceholder: "Filter scripts...",
                btnRefresh: "Refresh",
                emptySearch: "Search by game title or AppID",
                emptyScripts: "No installed .lua scripts found",
                btnUnlock: "Unlock",
                btnUnlockShort: "Unlock",
                btnDetails: "Details",
                dlcTitle: "Included DLCs",
                noDlc: "No standalone DLCs",
                detailsLoading: "Loading details...",
                detailsRetired: "This app was delisted by its publisher; showing retained public metadata.",
                detailsNoDesc: "No description available",
                detailsFailed: "Failed to load details. Please check your network connection.",
                cloudTitle: "WebDAV Cloud Saves",
                cloudEnable: "Enable WebDAV Cloud Save Sync",
                cloudUrl: "WebDAV Server URL (e.g. Nextcloud / Alist / Jianguoyun)",
                cloudUser: "Username / Account",
                cloudPass: "App Password / Token",
                cloudPassSaved: "Saved (leave blank to keep)",
                cloudRoot: "Remote Root Directory",
                btnTest: "Test Connection",
                btnSave: "Save Settings",
                btnBackup: "Backup",
                btnRestore: "Restore",
                btnLaunch: "Play",
                btnDisable: "Disable",
                btnEnable: "Enable",
                btnDelete: "Delete",
                statusActive: "Active",
                statusDisabled: "Disabled",
                doctorBtn: "Doctor",
                doctorTitle: "System Diagnostics (Doctor)",
                btnRerunDoctor: "Re-run",
                doctorHealthy: "System Healthy",
                doctorAttention: "Attention Required",
                doctorRunning: "Running diagnostics...",
                doctorPass: "Pass",
                doctorWarn: "Warning",
                doctorError: "Error",
                doctorInfo: "Info",
                cloudHistoryTitle: "Recent Sync History",
                cloudHistoryEmpty: "No sync history yet",
                cloudActionBackup: "Backup",
                cloudActionRestore: "Restore",
                cloudStatusSuccess: "Success",
                cloudStatusFailed: "Failed",
                cloudStatusProgress: "In progress",
                settingsBtn: "Settings",
                settingsTitle: "Settings",
                autostartEnable: "Start daemon at login",
                autostartHint: "Registers a per-user login item (Windows Run key / Linux autostart). Starts only the local daemon and dashboard, never Steam.",
                settingsCloudEnable: "Enable cloud save sync (WebDAV)",
                settingsSaved: "✅ Saved",
                settingsFailed: "❌ Save failed",
                hooksLabel: "Hooks",
                installWorking: "Deploying...",
                launchFailed: "Launch request failed",
                coreInstallOk: "Core engine deployed to Steam directory. Restart Steam to apply.",
                coreInstallFail: "Core installation failed",
                coreUninstallConfirmTitle: "Uninstall Injection Core",
                coreUninstallConfirm: "Remove OmniSteam injection core from the Steam directory?",
                coreUninstallOk: "Core uninstalled. Steam is back to stock.",
                coreUninstallNone: "No Core files found to remove",
                ticketImportOk: "Imported Denuvo game",
                ticketImportFail: "Import failed",
                unlockConfirmTitle: "Unlock Script Ready",
                unlockConfirmMsg: "Launch or install this game in Steam right now?",
                unlockLaunchNow: "Launch Now",
                unlockLater: "Later",
                unlockSuccess: "Unlock script generated and loaded",
                unlockFail: "Failed to write unlock script",
                backupOk: "Saves backed up",
                backupFail: "Backup failed",
                backupHint: "Configure a valid WebDAV server in Cloud Save settings first",
                restoreTitle: "Restore Cloud Saves",
                restoreConfirm: "Current local saves will be overwritten by the cloud backup. Continue?",
                restoreOk: "Saves restored from cloud",
                restoreFail: "Restore failed",
                restoreNoBackup: "No cloud backup available",
                deleteConfirmTitle: "Delete Unlock Script",
                deleteConfirm: "Delete this unlock script permanently?",
                cloudTesting: "Connecting to WebDAV server...",
                cloudTestOk: "✅ WebDAV connected & authenticated!",
                cloudTestFail: "❌ Connection failed",
                cloudSaveOk: "WebDAV cloud settings saved",
                cloudSaveFail: "Failed to save settings",
                cancel: "Cancel",
                confirm: "Confirm",
                requestError: "Request failed. Check the local manager service and network.",
                keyToolBtn: "Key Toolbox",
                depotKeyPillTitle: "Click to look up or merge Depot Keys",
                keyModalTitle: "Depot Key Lookup & Merge",
                keyModalDesc: "Paste 'DepotID: Key', space-separated pairs, or Lua addappid(...) lines. Check against your local DB first, then merge into the local overlay (applies immediately and survives remote refreshes).",
                keyOverwriteLabel: "Overwrite different existing keys (off by default)",
                keyCheckBtn: "1. Check in DB",
                keyMergeBtn: "2. Merge New Keys",
                keyHasKeys: "Keys in DB",
                keyNoKeys: "No keys in DB",
                keyMatchedShort: "keys",
                keyStatusNew: "New",
                keyStatusSame: "Already in DB",
                keyStatusConflict: "Conflict (differs)",
                keyStatusInvalid: "Invalid format",
                keyExistingPrefix: "DB:",
                keyPasteEmpty: "Please paste at least one Depot Key",
                keyPreviewHint: "Click '1. Check in DB' to preview before merging",
                keyMergedOk: "Merged! Active immediately and saved to local overlay",
                keyMatchedOfficial: "Official depots matched",
                keyTabLocal: "Local Import / Paste",
                keyTabOnline: "Online Lua Library",
                keyPickLuaBtn: "Pick .lua Files",
                pantoolsSearchBtn: "Search Library",
                pantoolsTip: "Quark requires login for non-image downloads. Click 'Get Link', download the small .lua via browser/Quark, then drop it into 'Local Import' to merge. Links last 24h.",
                pantoolsBackBtn: "← Back to results",
                pantoolsFolderHint: "Lua files inside folder",
                pantoolsEmptyHint: "Search by AppID (recommended) or title, or click 'Search Lua Library' in game details.",
                searchInLibBtn: "Lua Library",
                openLinkBtn: "Open Link",
                copyLinkBtn: "Copy Link",
                getLinkBtn: "Get Link",
                viewFolderBtn: "Open Folder"
            }
        };

        let g_currentLang = localStorage.getItem('omni_lang') || 'zh';
        function t(key) {
            return (I18N[g_currentLang] && I18N[g_currentLang][key]) ? I18N[g_currentLang][key] : key;
        }
        let g_allScripts = [];
        let g_lastSearchResults = [];
        let g_lastStatus = null;
        let g_lastCoreHooks = null;

        const ICONS = {
            game: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.8" stroke-linecap="round" stroke-linejoin="round"><path d="M6 11h4m-2-2v4m7-2h.01M17 13h.01"/><path d="M17.3 5H6.7a4.5 4.5 0 0 0-4.4 3.6l-1 5.7A2.6 2.6 0 0 0 5.6 17l2.2-2.2h8.4l2.2 2.2a2.6 2.6 0 0 0 4.3-2.7l-1-5.7A4.5 4.5 0 0 0 17.3 5Z"/></svg>`,
            search: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="1.6" stroke-linecap="round"><circle cx="11" cy="11" r="7"/><path d="m21 21-4.3-4.3"/></svg>`,
            play: `<svg viewBox="0 0 24 24" fill="currentColor"><path d="M8 5v14l11-7z"/></svg>`,
            backup: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M17.5 19H9a7 7 0 1 1 6.71-9h1.79a4.5 4.5 0 1 1 0 9Z"/><path d="M12 13v5m-2-3 2 2 2-2" transform="rotate(180 12 15)"/></svg>`,
            restore: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M3 12a9 9 0 1 0 3-6.7L3 8"/><path d="M3 3v5h5"/></svg>`,
            trash: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round" stroke-linejoin="round"><path d="M3 6h18M8 6V4h8v2M19 6l-1 14H6L5 6M10 11v6M14 11v6"/></svg>`,
            info: `<svg viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2" stroke-linecap="round"><circle cx="12" cy="12" r="9"/><path d="M12 16v-4M12 8h.01"/></svg>`,
            check: `<svg viewBox="0 0 24 24" fill="none" stroke="var(--success)" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"><circle cx="12" cy="12" r="9"/><path d="m8.5 12 2.5 2.5 4.5-5"/></svg>`,
            warn: `<svg viewBox="0 0 24 24" fill="none" stroke="var(--warning)" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"><path d="M10.3 3.9 1.8 18a2 2 0 0 0 1.7 3h17a2 2 0 0 0 1.7-3L13.7 3.9a2 2 0 0 0-3.4 0Z"/><path d="M12 9v4M12 17h.01"/></svg>`
        };

        // --- Toast & Custom Confirm ---
        function toast(message, type = 'info', duration = 4600) {
            const stack = document.getElementById('toastStack');
            const el = document.createElement('div');
            el.className = 'toast ' + (type === 'success' ? 'success' : type === 'error' ? 'error' : '');
            const icon = type === 'success' ? ICONS.check : type === 'error' ? ICONS.warn : ICONS.info;
            el.innerHTML = `<div style="flex-shrink:0;margin-top:1px;width:17px;height:17px;">${icon}</div><div>${escapeHtml(message)}</div>`;
            stack.appendChild(el);
            const dismiss = () => {
                if (el.classList.contains('leaving')) return;
                el.classList.add('leaving');
                setTimeout(() => el.remove(), 280);
            };
            el.addEventListener('click', dismiss);
            setTimeout(dismiss, duration);
        }

        function ensureConfirmModal() {
            let mask = document.getElementById('confirmModal');
            if (mask) return mask;
            mask = document.createElement('div');
            mask.id = 'confirmModal';
            mask.className = 'modal-mask';
            mask.style.zIndex = '1500';
            mask.innerHTML = `
                <div class="modal-box" style="max-width:420px;">
                    <div class="modal-header">
                        <h3 id="confirmModalTitle">${t('confirm')}</h3>
                        <button class="modal-close-btn" style="position:static;" id="confirmModalX">✕</button>
                    </div>
                    <div class="modal-body">
                        <p id="confirmModalText" style="font-size:13px; color:var(--text-muted); line-height:1.65; white-space:pre-line;"></p>
                        <div style="display:flex; justify-content:flex-end; gap:10px; margin-top:6px;">
                            <button class="btn-secondary" id="confirmModalCancel">${t('cancel')}</button>
                            <button class="btn-primary" id="confirmModalOk">${t('confirm')}</button>
                        </div>
                    </div>
                </div>`;
            document.body.appendChild(mask);
            return mask;
        }

        function showConfirm(text, options = {}) {
            return new Promise(resolve => {
                const mask = ensureConfirmModal();
                document.getElementById('confirmModalTitle').textContent = options.title || t('confirm');
                document.getElementById('confirmModalText').textContent = text;
                const okBtn = document.getElementById('confirmModalOk');
                const cancelBtn = document.getElementById('confirmModalCancel');
                const xBtn = document.getElementById('confirmModalX');
                okBtn.textContent = options.okText || t('confirm');
                cancelBtn.textContent = options.cancelText || t('cancel');
                okBtn.className = options.danger ? 'btn-danger' : 'btn-primary';
                let done = false;
                const finish = (val) => {
                    if (done) return;
                    done = true;
                    mask.classList.remove('open');
                    mask.onclick = null;
                    document.removeEventListener('keydown', onKey);
                    resolve(val);
                };
                const onKey = (e) => {
                    if (e.key === 'Escape') { e.stopImmediatePropagation(); finish(false); }
                };
                okBtn.onclick = () => finish(true);
                cancelBtn.onclick = () => finish(false);
                xBtn.onclick = () => finish(false);
                mask.onclick = (e) => { if (e.target === mask) finish(false); };
                document.addEventListener('keydown', onKey, true);
                mask.classList.add('open');
                setTimeout(() => okBtn.focus(), 40);
            });
        }

        function openModal(id) {
            document.getElementById(id).classList.add('open');
        }
        function closeModalById(id) {
            document.getElementById(id).classList.remove('open');
        }
        document.addEventListener('keydown', (e) => {
            if (e.key !== 'Escape') return;
            const open = Array.from(document.querySelectorAll('.modal-mask.open')).filter(m => m.id !== 'confirmModal');
            if (open.length) closeModalById(open[open.length - 1].id);
        });

        function applyLanguage() {
            document.documentElement.lang = g_currentLang === 'zh' ? 'zh-CN' : 'en';
            document.getElementById('langToggleBtn').textContent = t('langToggle');
            document.querySelectorAll('[data-i18n]').forEach(el => {
                const k = el.getAttribute('data-i18n');
                if (I18N[g_currentLang][k]) el.textContent = I18N[g_currentLang][k];
            });
            document.getElementById('queryInput').placeholder = t('searchPlaceholder');
            document.getElementById('scriptFilterInput').placeholder = t('filterPlaceholder');
            document.querySelectorAll('[data-i18n-title]').forEach(el => {
                const k = el.getAttribute('data-i18n-title');
                if (I18N[g_currentLang][k]) el.title = I18N[g_currentLang][k];
            });
            if (g_lastStatus) renderStatus(g_lastStatus);
            renderScripts(filteredScripts());
            if (g_lastSearchResults.length > 0) renderSearchResults(g_lastSearchResults);
        }
        function toggleLanguage() {
            g_currentLang = (g_currentLang === 'zh') ? 'en' : 'zh';
            localStorage.setItem('omni_lang', g_currentLang);
            if (g_lastStatus) { const s = g_lastStatus; g_lastStatus = null; renderStatus(s); }
            applyLanguage();
        }

        function handleSearchKey(event) {
            if (event.isComposing) return;
            if (event.key === 'Enter') searchGames();
        }

        function toggleHookDetails() {
            const row = document.getElementById('hookTagRow');
            const badge = document.getElementById('hookSummaryBadge');
            row.classList.toggle('open');
            badge.classList.toggle('expanded', row.classList.contains('open'));
        }

        function renderHookPills(core) {
            const row = document.getElementById('hookPills');
            const badge = document.getElementById('hookSummaryBadge');
            const badgeText = document.getElementById('hookSummaryText');
            g_lastCoreHooks = core;
            const entries = [];
            if (core && core.hooks && Object.keys(core.hooks).length > 0) {
                for (const [name, active] of Object.entries(core.hooks)) entries.push([name, !!active]);
            } else if (core && (core.checkAppOwnershipHook || core.installed)) {
                entries.push(['CheckAppOwnership', !!core.checkAppOwnershipHook]);
                entries.push(['ConfigStore', !!core.configStoreHook]);
                entries.push(['IPC', !!core.ipcHook]);
            }
            if (entries.length === 0) {
                badge.style.display = 'none';
                document.getElementById('hookTagRow').classList.remove('open');
                badge.classList.remove('expanded');
                return;
            }
            const activeCount = entries.filter(e => e[1]).length;
            const sig = entries.map(e => e[0] + ':' + (e[1] ? '1' : '0')).join(',') + '|' + g_currentLang;
            if (row.dataset.sig === sig && badge.style.display !== 'none') return;
            row.dataset.sig = sig;
            row.innerHTML = '';
            badge.style.display = 'inline-flex';
            badgeText.textContent = `${activeCount}/${entries.length} ${t('hooksLabel')}`;
            const healthy = activeCount === entries.length && activeCount > 0;
            badge.style.background = healthy ? 'var(--success-soft)' : 'var(--warning-soft)';
            badge.style.color = healthy ? 'var(--success)' : 'var(--warning)';
            badge.style.borderColor = healthy ? 'rgba(52, 211, 153, 0.25)' : 'rgba(251, 191, 36, 0.25)';
            for (const [name, active] of entries) {
                const pill = document.createElement('span');
                pill.className = active ? 'hook-pill active' : 'hook-pill';
                pill.textContent = name;
                row.appendChild(pill);
            }
        }

        function renderStatus(data) {
            const prevSerialized = JSON.stringify(g_lastStatus);
            g_lastStatus = data;
            // Skip redundant DOM writes on unchanged 3s status polls.
            if (prevSerialized === JSON.stringify(data) && document.getElementById('steamStatusText').textContent) {
                return;
            }
            document.getElementById('hookPills').dataset.sig = '';
            const sDot = document.getElementById('steamDot');
            const sText = document.getElementById('steamStatusText');
            sDot.className = data.steamRunning ? 'dot online' : 'dot';
            sText.textContent = data.steamRunning ? `${t('steamOnline')} (PID ${data.steamPid})` : t('steamOffline');
            document.getElementById('depotKeyStatus').textContent = `${t('depotKeys')}: ${(data.depotKeysCount || 0).toLocaleString()}`;

            const cDot = document.getElementById('coreStatusDot');
            const cTitle = document.getElementById('coreStatusTitle');
            const cTarget = document.getElementById('coreTargetInfo');
            if (data.steamRunning && data.core && data.core.active) {
                cDot.className = 'dot online';
                cTitle.textContent = t('coreReady');
                cTarget.textContent = `v${data.core.installedVersion || '1.0.0'} · ${data.core.targetModule || 'steamclient'}`;
                renderHookPills(data.core);
            } else if (data.core && data.core.installed) {
                cDot.className = 'dot warning';
                cTitle.textContent = t('coreStandby');
                cTarget.textContent = `v${data.core.installedVersion || '1.0.0'}`;
                renderHookPills(null);
            } else {
                cDot.className = 'dot';
                cTitle.textContent = t('coreUninstalled');
                cTarget.textContent = '';
                renderHookPills(null);
            }
            const btnLaunch = document.getElementById('btnLaunchSteam');
            if (btnLaunch) btnLaunch.style.display = (!data.steamRunning && data.core && data.core.installed) ? 'inline-flex' : 'none';
        }

        async function fetchStatus() {
            try {
                const res = await fetch('/api/status');
                const data = await res.json();
                renderStatus(data);
            } catch(e) {}
        }

        async function launchSteam() {
            const btn = document.getElementById('btnLaunchSteam');
            btn.disabled = true;
            try {
                const res = await fetch('/api/steam/launch', { method: 'POST' });
                const data = await res.json();
                toast(data.message || (data.success ? 'Steam launch requested' : t('launchFailed')), data.success ? 'success' : 'error');
            } catch(e) {
                toast(t('launchFailed') + ': ' + e, 'error');
            } finally {
                btn.disabled = false;
                fetchStatus();
            }
        }

        async function installCore() {
            const channel = document.getElementById('channelSelect').value;
            const btn = document.getElementById('btnInstallCore');
            const label = btn.querySelector('span');
            label.textContent = t('installWorking');
            btn.disabled = true;

            try {
                const res = await fetch('/api/core/install', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ channel })
                });
                const data = await res.json();
                if (data.success) {
                    toast(data.message || t('coreInstallOk'), 'success', 6500);
                    fetchStatus();
                } else {
                    toast(`${t('coreInstallFail')}: ${data.message || ''}`, 'error', 7000);
                }
            } catch(e) {
                toast(t('requestError'), 'error');
            } finally {
                label.textContent = t('btnInstall');
                btn.disabled = false;
            }
        }

        async function uninstallCore() {
            if (!(await showConfirm(t('coreUninstallConfirm'), { title: t('coreUninstallConfirmTitle'), danger: true }))) return;
            try {
                const res = await fetch('/api/core/uninstall', { method: 'POST' });
                const data = await res.json();
                toast(data.success ? t('coreUninstallOk') : t('coreUninstallNone'), data.success ? 'success' : 'info');
            } catch(e) {
                toast(t('requestError'), 'error');
            }
            fetchStatus();
        }

        // Ticket Dropzone Handlers
        const dropzone = document.getElementById('ticketDropzone');
        ['dragenter', 'dragover'].forEach(name => {
            dropzone.addEventListener(name, (e) => { e.preventDefault(); dropzone.classList.add('dragover'); });
        });
        ['dragleave', 'drop'].forEach(name => {
            dropzone.addEventListener(name, (e) => { e.preventDefault(); dropzone.classList.remove('dragover'); });
        });
        dropzone.addEventListener('drop', (e) => {
            if (e.dataTransfer.files && e.dataTransfer.files[0]) uploadTicketFile(e.dataTransfer.files[0]);
        });
        function handleTicketSelect(e) {
            if (e.target.files && e.target.files[0]) {
                uploadTicketFile(e.target.files[0]);
                e.target.value = '';
            }
        }

        async function uploadTicketFile(file) {
            const reader = new FileReader();
            reader.onload = async () => {
                try {
                    const res = await fetch('/api/denuvo/upload', {
                        method: 'POST',
                        headers: { 'Content-Type': 'application/octet-stream', 'X-Filename': encodeURIComponent(file.name) },
                        body: reader.result
                    });
                    const data = await res.json();
                    if (data.success) {
                        let msg = `${t('ticketImportOk')}【${data.gameName}】(AppID: ${data.appId})！\nDLC: ${data.dlcCount} · Depot Keys: ${data.resolvedDepotKeysCount}`;
                        if (data.missingDepots && data.missingDepots.length > 0) {
                            msg += `\n⚠️ ${data.missingDepots.length} depot keys missing.`;
                        }
                        toast(msg, 'success', 7500);
                        loadScripts();
                    } else {
                        toast(`${t('ticketImportFail')}: ${data.message || ''}`, 'error');
                    }
                } catch(e) {
                    toast(t('requestError'), 'error');
                }
            };
            if (file.name.endsWith('.txt')) reader.readAsText(file);
            else reader.readAsArrayBuffer(file);
        }

        // If the search box receives "depotId: hexkey" or addappid(...) text, route
        // straight into the Key Toolbox instead of Steam Store search.
        function looksLikeKeyText(text) {
            return /(?:\d{2,10}\s*[:：,=\t ]\s*[0-9a-fA-F]{64})|(?:addappid\s*\()/i.test(text);
        }

        async function searchGames() {
            const q = document.getElementById('queryInput').value.trim();
            if (!q) return;
            if (looksLikeKeyText(q)) {
                openKeyModal(q);
                return;
            }
            const cc = document.getElementById('regionSelect').value;
            const btn = document.getElementById('searchBtn');
            btn.querySelector('span').textContent = t('searching');
            btn.disabled = true;

            const container = document.getElementById('searchResults');
            container.innerHTML = `<div class="empty-placeholder"><div class="empty-orb">${ICONS.search}</div><span>${t('searchConnecting')}</span></div>`;

            try {
                const res = await fetch(`/api/search?q=${encodeURIComponent(q).replace(/'/g, '%27')}&cc=${encodeURIComponent(cc).replace(/'/g, '%27')}`);
                const data = await res.json();
                g_lastSearchResults = Array.isArray(data) ? data : [];
                if (g_lastSearchResults.length === 0) {
                    container.innerHTML = `<div class="empty-placeholder"><div class="empty-orb">${ICONS.search}</div><span>${escapeHtml(t('searchEmptyResult'))}</span></div>`;
                    return;
                }
                renderSearchResults(g_lastSearchResults);
            } catch(e) {
                container.innerHTML = `<div class="empty-placeholder">${escapeHtml(t('searchFailed'))}</div>`;
            } finally {
                btn.querySelector('span').textContent = t('btnSearch');
                btn.disabled = false;
            }
        }

        // Builds a candidate image list: real Steam search tiny_image (hashed path),
        // then legacy header.jpg on alternate CDNs. Each failed URL advances one step.
        function buildThumbCandidates(item) {
            const list = [];
            if (item.tinyImage) list.push(item.tinyImage);
            list.push(`https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/${item.appId}/header.jpg`);
            list.push(`https://cdn.cloudflare.steamstatic.com/steam/apps/${item.appId}/header.jpg`);
            return Array.from(new Set(list));
        }

        const g_failedThumbUrls = new Set();
        function attachImageFallback(img, candidates, onAllFailed) {
            // Skip URLs that already failed (e.g. 404) in this session to avoid
            // re-firing dozens of failing CDN requests on every list rebuild.
            const pending = candidates.filter(u => u && !g_failedThumbUrls.has(u));
            if (!pending.length) {
                if (onAllFailed) onAllFailed();
                return;
            }
            let idx = 0;
            let currentUrl = '';
            const tryNext = () => {
                if (idx >= pending.length) {
                    if (onAllFailed) onAllFailed();
                    return;
                }
                currentUrl = pending[idx++];
                img.src = currentUrl;
            };
            img.onerror = () => {
                if (currentUrl) g_failedThumbUrls.add(currentUrl);
                if (g_failedThumbUrls.size > 4000) g_failedThumbUrls.clear();
                tryNext();
            };
            tryNext();
        }

        function keyBadgeHtml(item) {
            const n = Number(item.keyCount || 0);
            if (n > 0) {
                return `<span class="key-badge has-key" data-appid="${item.appId}" title="${escapeHtml(t('keyHasKeys'))}">🔑 ${n} ${escapeHtml(t('keyMatchedShort'))}</span>`;
            }
            return `<span class="key-badge" data-appid="${item.appId}" title="${escapeHtml(t('keyNoKeys'))}">${escapeHtml(t('keyNoKeys'))}</span>`;
        }

        // Refresh exact key counts for visible search rows from the in-memory DB
        // (zero store network calls; never marks unrelated rows as having keys).
        async function refreshVisibleKeyBadges() {
            if (!g_lastSearchResults.length) return;
            const appIds = g_lastSearchResults.map(x => x.appId);
            try {
                const res = await fetch('/api/keys/app-counts', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ appIds })
                });
                const data = await res.json();
                const counts = (data && data.counts) || {};
                g_lastSearchResults.forEach(it => {
                    if (counts[it.appId] !== undefined) it.keyCount = counts[it.appId];
                });
                document.querySelectorAll('#searchResults .key-badge[data-appid]').forEach(el => {
                    const id = el.getAttribute('data-appid');
                    if (counts[id] === undefined) return;
                    const n = Number(counts[id]);
                    el.classList.toggle('has-key', n > 0);
                    el.textContent = n > 0 ? `🔑 ${n} ${t('keyMatchedShort')}` : t('keyNoKeys');
                    el.title = n > 0 ? t('keyHasKeys') : t('keyNoKeys');
                });
            } catch (e) {}
        }

        function renderSearchResults(data) {
            const container = document.getElementById('searchResults');
            container.innerHTML = '';
            data.forEach((item, idx) => {
                const div = document.createElement('div');
                div.className = 'list-row';
                div.style.setProperty('--row-index', idx);
                const thumbHtml = `
                    <div class="game-art-box">${ICONS.game}
                        <img class="game-art" alt="" style="position:absolute;inset:0;" onload="this.classList.add('loaded')">
                    </div>`;
                div.innerHTML = `
                    <div class="row-main" onclick="viewGameDetails(${item.appId})" style="cursor:pointer;">
                        ${thumbHtml}
                        <div class="row-text">
                            <span class="row-title" title="${escapeHtml(item.name)}">${escapeHtml(item.name)}</span>
                            <span class="row-desc" style="display:flex; align-items:center; gap:6px; flex-wrap:wrap;">
                                <span>AppID ${item.appId}</span> ${keyBadgeHtml(item)}
                            </span>
                        </div>
                    </div>
                    <div class="btn-group">
                        <button class="btn-secondary btn-sm" onclick="viewGameDetails(${item.appId})">${t('btnDetails')}</button>
                        <button class="btn-primary btn-sm" onclick="unlockGame(${item.appId}, '${encodeURIComponent(item.name).replace(/'/g, '%27')}')">${t('btnUnlockShort')}</button>
                    </div>`;
                container.appendChild(div);
                const img = div.querySelector('img.game-art');
                attachImageFallback(img, buildThumbCandidates(item), () => {
                    if (img) img.remove();
                });
            });
        }

        // ---- Depot Key Toolbox ----
        let g_keyPreviewText = '';

        function openKeyModal(prefillText, tabName = 'local') {
            openModal('keyModal');
            switchKeyTab(tabName);
            if (typeof prefillText === 'string' && prefillText) {
                if (tabName === 'online') {
                    document.getElementById('pantoolsQueryInput').value = prefillText;
                    searchPantools();
                    return;
                }
                document.getElementById('keyPasteInput').value = prefillText;
                document.getElementById('keyPreviewList').innerHTML = '';
                document.getElementById('keySummaryChips').innerHTML = '';
                document.getElementById('keyMergeBtn').disabled = true;
                checkPastedKeys();
            }
        }
        function closeKeyModal() {
            closeModalById('keyModal');
        }

        function keyStatusLabel(status) {
            switch (status) {
                case 'new': return t('keyStatusNew');
                case 'same': return t('keyStatusSame');
                case 'conflict': return t('keyStatusConflict');
                default: return t('keyStatusInvalid');
            }
        }

        function renderKeyPreview(data) {
            const summary = data.summary || { new: 0, same: 0, conflict: 0, invalid: 0 };
            const chips = document.getElementById('keySummaryChips');
            chips.innerHTML = [
                summary.new ? `<span class="key-badge has-key">🆕 ${t('keyStatusNew')}: ${summary.new}</span>` : '',
                summary.same ? `<span class="key-badge">✓ ${t('keyStatusSame')}: ${summary.same}</span>` : '',
                summary.conflict ? `<span class="key-badge partial">⚠️ ${t('keyStatusConflict')}: ${summary.conflict}</span>` : '',
                summary.invalid ? `<span class="key-badge">${t('keyStatusInvalid')}: ${summary.invalid}</span>` : ''
            ].join('');

            const list = document.getElementById('keyPreviewList');
            list.innerHTML = '';
            (data.items || []).forEach(it => {
                const row = document.createElement('div');
                row.className = 'key-preview-item ' + it.status;
                const badgeCls = it.status === 'new' ? 'has-key' : (it.status === 'conflict' ? 'partial' : '');
                const keyText = it.keyHex.length === 64 ? (it.keyHex.slice(0, 12) + '…' + it.keyHex.slice(-8)) : escapeHtml(it.keyHex || '(empty)');
                let detail = `<div><span style="font-weight:700;">Depot ${it.depotId || '?'}</span> <span class="key-badge ${badgeCls}">${keyStatusLabel(it.status)}</span></div>`;
                detail += `<div class="key-mono" style="color:var(--text-muted);">${escapeHtml(keyText)}</div>`;
                if (it.existingKeyHex) {
                    const exShort = it.existingKeyHex.slice(0, 12) + '…' + it.existingKeyHex.slice(-8);
                    detail += `<div class="key-mono" style="color:#fbbf24; font-size:10.5px;">${escapeHtml(t('keyExistingPrefix'))} ${exShort}</div>`;
                }
                row.innerHTML = detail;
                list.appendChild(row);
            });

            const overwrite = document.getElementById('keyOverwriteChk').checked;
            const actionable = summary.new + (overwrite ? summary.conflict : 0);
            document.getElementById('keyMergeBtn').disabled = actionable === 0;
            document.getElementById('keyMergeBtn').textContent = `${t('keyMergeBtn')} (${actionable})`;
        }

        document.getElementById('keyOverwriteChk')?.addEventListener('change', () => {
            if (g_keyPreviewText) checkPastedKeys();
        });
        document.getElementById('keyPasteInput')?.addEventListener('input', () => {
            g_keyPreviewText = '';
            document.getElementById('keyMergeBtn').disabled = true;
        });

        async function checkPastedKeys() {
            const text = document.getElementById('keyPasteInput').value.trim();
            if (!text) {
                toast(t('keyPasteEmpty'), 'info');
                return;
            }
            const btn = document.getElementById('keyCheckBtn');
            btn.disabled = true;
            try {
                const res = await fetch('/api/keys/check', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ text })
                });
                const data = await res.json();
                if (data.success) {
                    g_keyPreviewText = text;
                    renderKeyPreview(data);
                } else {
                    toast(data.message || t('requestError'), 'error');
                }
            } catch (e) {
                toast(t('requestError'), 'error');
            } finally {
                btn.disabled = false;
            }
        }

        async function mergePastedKeys() {
            const text = document.getElementById('keyPasteInput').value.trim();
            if (!text || text !== g_keyPreviewText) {
                toast(t('keyPreviewHint'), 'info');
                return;
            }
            const overwrite = document.getElementById('keyOverwriteChk').checked;
            const btn = document.getElementById('keyMergeBtn');
            btn.disabled = true;
            try {
                const res = await fetch('/api/keys/merge', {
                    method: 'POST',
                    headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ text, overwrite })
                });
                const data = await res.json();
                if (data.success) {
                    toast(`✨ ${t('keyMergedOk')}\n+${data.added} · ~${data.updated} · Total ${Number(data.totalKeys).toLocaleString()}`, 'success', 6500);
                    document.getElementById('depotKeyStatus').textContent = `${t('depotKeys')}: ${Number(data.totalKeys).toLocaleString()}`;
                    g_keyPreviewText = '';
                    if (data.preview) renderKeyPreview(data.preview);
                    refreshVisibleKeyBadges();
                } else {
                    toast(data.message || t('requestError'), 'error');
                    btn.disabled = false;
                }
            } catch (e) {
                toast(t('requestError'), 'error');
                btn.disabled = false;
            }
        }


        // ---- PanTools Library & Local File Import ----
        let g_lastPantoolsSearchPayload = null;

        function switchKeyTab(tabName) {
            const isLocal = tabName !== 'online';
            document.getElementById('keyTabLocalPane').style.display = isLocal ? 'block' : 'none';
            document.getElementById('keyTabOnlinePane').style.display = isLocal ? 'none' : 'block';
            document.getElementById('keyTabLocalBtn').className = isLocal ? 'btn-primary btn-sm' : 'btn-secondary btn-sm';
            document.getElementById('keyTabOnlineBtn').className = isLocal ? 'btn-secondary btn-sm' : 'btn-primary btn-sm';
        }

        function searchGameInLuaLibrary() {
            const appIdText = document.getElementById('modalAppId').textContent.replace(/[^0-9]/g, '');
            closeModal();
            openKeyModal(appIdText || '', 'online');
        }

        async function handleKeyLuaFiles(fileList) {
            if (!fileList || !fileList.length) return;
            switchKeyTab('local');
            const texts = [];
            for (const f of Array.from(fileList)) {
                const txt = await f.text();
                texts.push(txt);
            }
            const ta = document.getElementById('keyPasteInput');
            const prev = ta.value.trim();
            ta.value = (prev ? prev + '\n' : '') + texts.join('\n');
            document.getElementById('keyLuaFileInput').value = '';
            await checkPastedKeys();
        }

        // Drag & drop .lua files anywhere into the Key Toolbox modal
        (function bindKeyModalDrop() {
            const modal = document.getElementById('keyModal');
            if (!modal) return;
            ['dragenter', 'dragover'].forEach(ev => modal.addEventListener(ev, e => { e.preventDefault(); e.stopPropagation(); }));
            modal.addEventListener('drop', e => {
                e.preventDefault();
                e.stopPropagation();
                if (e.dataTransfer && e.dataTransfer.files && e.dataTransfer.files.length) {
                    handleKeyLuaFiles(e.dataTransfer.files);
                }
            });
        })();

        function renderPantoolsItems(items) {
            const box = document.getElementById('pantoolsResultsList');
            box.innerHTML = '';
            if (!items || items.length === 0) {
                box.innerHTML = `<div class="empty-placeholder" style="padding:16px; font-size:12px;">${g_currentLang === 'zh' ? '没有找到匹配的 Lua 文件' : 'No matching Lua files found'}</div>`;
                return;
            }
            items.forEach(it => {
                const row = document.createElement('div');
                row.className = 'key-preview-item';
                row.style.flexDirection = 'row';
                row.style.justifyContent = 'space-between';
                row.style.alignItems = 'center';
                row.style.gap = '10px';
                const icon = it.isDir ? '📁' : '📄';
                row.innerHTML = `
                    <div style="min-width:0; flex:1;">
                        <div style="font-weight:600; font-size:12px; white-space:nowrap; overflow:hidden; text-overflow:ellipsis;" title="${escapeHtml(it.name)}">${icon} ${escapeHtml(it.name)}</div>
                        <div style="font-size:11px; color:var(--text-muted); margin-top:2px;">${escapeHtml(it.sizeText || '')}</div>
                    </div>
                    <div class="pantools-btn-group" style="display:flex; gap:6px; flex-shrink:0;"></div>`;
                const btnGroup = row.querySelector('.pantools-btn-group');
                if (it.isDir) {
                    const openBtn = document.createElement('button');
                    openBtn.className = 'btn-secondary btn-sm';
                    openBtn.textContent = t('viewFolderBtn');
                    openBtn.onclick = () => openPantoolsFolder(it);
                    btnGroup.appendChild(openBtn);
                } else {
                    const getBtn = document.createElement('button');
                    getBtn.className = 'btn-primary btn-sm';
                    getBtn.textContent = t('getLinkBtn');
                    getBtn.onclick = () => fetchPantoolsShareLink(it, getBtn);
                    btnGroup.appendChild(getBtn);
                }
                box.appendChild(row);
            });
        }

        async function searchPantools() {
            const keyword = document.getElementById('pantoolsQueryInput').value.trim();
            if (!keyword) return;
            const userId = document.getElementById('pantoolsUserInput').value.trim() || 'u_Elx65wZv';
            const btn = document.getElementById('pantoolsSearchBtn');
            btn.disabled = true;
            document.getElementById('pantoolsShareResult').innerHTML = '';
            document.getElementById('pantoolsBreadcrumb').style.display = 'none';
            document.getElementById('pantoolsResultsList').innerHTML = `<div class="empty-placeholder" style="padding:18px; font-size:12px;">⏳ ${g_currentLang === 'zh' ? '正在搜索 Lua 宝库...' : 'Searching...'}</div>`;
            try {
                const payload = { keyword, userId };
                const res = await fetch('/api/lua-source/search', {
                    method: 'POST', headers: { 'Content-Type': 'application/json' }, body: JSON.stringify(payload)
                });
                const data = await res.json();
                if (data.success) {
                    g_lastPantoolsSearchPayload = payload;
                    g_lastPantoolsItems = data.items || [];
                    renderPantoolsItems(g_lastPantoolsItems);
                } else {
                    document.getElementById('pantoolsResultsList').innerHTML = `<div class="empty-placeholder" style="padding:14px;">${escapeHtml(data.message || t('requestError'))}</div>`;
                }
            } catch (e) {
                document.getElementById('pantoolsResultsList').innerHTML = `<div class="empty-placeholder" style="padding:14px;">${escapeHtml(t('requestError'))}</div>`;
            } finally {
                btn.disabled = false;
            }
        }

        let g_lastPantoolsItems = [];

        function backToPantoolsResults() {
            document.getElementById('pantoolsBreadcrumb').style.display = 'none';
            renderPantoolsItems(g_lastPantoolsItems);
        }

        async function openPantoolsFolder(folder) {
            const userId = document.getElementById('pantoolsUserInput').value.trim() || 'u_Elx65wZv';
            document.getElementById('pantoolsBreadcrumb').style.display = 'flex';
            document.getElementById('pantoolsResultsList').innerHTML = `<div class="empty-placeholder" style="padding:18px; font-size:12px;">⏳ ...</div>`;
            try {
                const res = await fetch('/api/lua-source/search', {
                    method: 'POST', headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ folderId: folder.id, parentPath: folder.parentPath, userId })
                });
                const data = await res.json();
                if (data.success) renderPantoolsItems(data.items || []);
            } catch (e) {
                document.getElementById('pantoolsResultsList').innerHTML = `<div class="empty-placeholder" style="padding:14px;">${escapeHtml(t('requestError'))}</div>`;
            }
        }

        async function fetchPantoolsShareLink(item, btn, forceRefresh = false) {
            btn.disabled = true;
            const prevText = btn.textContent;
            btn.textContent = forceRefresh ? '更新中...' : '...';
            try {
                const userId = document.getElementById('pantoolsUserInput').value.trim() || 'u_Elx65wZv';
                const res = await fetch('/api/lua-source/share-link', {
                    method: 'POST', headers: { 'Content-Type': 'application/json' },
                    body: JSON.stringify({ fileId: item.id, fileName: item.name, fatherId: item.parentPath, userId, refresh: forceRefresh })
                });
                const data = await res.json();
                if (data.success) {
                    const copyText = data.pwd ? `${data.link}\n提取码: ${data.pwd}` : data.link;
                    const box = document.getElementById('pantoolsShareResult');
                    box.innerHTML = '';
                    const card = document.createElement('div');
                    card.style.cssText = 'padding:10px 12px; border-radius:12px; background:rgba(56,189,248,0.08); border:1px solid rgba(56,189,248,0.28); font-size:12px;';
                    const autoMsg = data.autoRefreshed ? `<div style="font-size:11px; color:#34d399; margin-bottom:4px;">✨ 检测到原分享已失效，已自动为你生成新链接</div>` : '';
                    card.innerHTML = `
                        ${autoMsg}
                        <div style="font-weight:600; margin-bottom:4px;">${escapeHtml(item.name)} ${data.pwd ? `(提取码: ${escapeHtml(data.pwd)})` : ''}</div>
                        <div class="key-mono" style="color:#7dd3fc; font-size:11.5px; margin-bottom:8px;">${escapeHtml(data.link)}</div>
                        <div class="share-btn-row" style="display:flex; gap:8px; flex-wrap:wrap;"></div>`;
                    const btnRow = card.querySelector('.share-btn-row');
                    const copyBtn = document.createElement('button');
                    copyBtn.className = 'btn-primary btn-sm';
                    copyBtn.textContent = t('copyLinkBtn');
                    copyBtn.onclick = async () => {
                        try { await navigator.clipboard.writeText(copyText); toast(g_currentLang === 'zh' ? '已复制链接和提取码！下载 .lua 后拖回本地导入' : 'Link & password copied!', 'success'); } catch (e) {}
                    };
                    const openBtn = document.createElement('a');
                    openBtn.className = 'btn-secondary btn-sm';
                    openBtn.href = data.link;
                    openBtn.target = '_blank';
                    openBtn.rel = 'noopener';
                    openBtn.textContent = t('openLinkBtn');

                    const refreshBtn = document.createElement('button');
                    refreshBtn.className = 'btn-secondary btn-sm';
                    refreshBtn.style.borderColor = 'rgba(251,146,60,0.5)';
                    refreshBtn.style.color = '#fb923c';
                    refreshBtn.textContent = g_currentLang === 'zh' ? '更新链接' : 'Refresh Link';
                    refreshBtn.title = g_currentLang === 'zh' ? '当网盘链接失效时，点此强制重新生成新链接' : 'Force generate a fresh share link';
                    refreshBtn.onclick = () => fetchPantoolsShareLink(item, refreshBtn, true);

                    btnRow.appendChild(copyBtn);
                    btnRow.appendChild(openBtn);
                    btnRow.appendChild(refreshBtn);
                    box.appendChild(card);
                } else {
                    toast(data.message || t('requestError'), 'error');
                }
            } catch (e) {
                toast(t('requestError'), 'error');
            } finally {
                btn.disabled = false;
                btn.textContent = forceRefresh ? (g_currentLang === 'zh' ? '更新链接' : 'Refresh Link') : t('getLinkBtn');
            }
        }

        let g_detailsRequestSeq = 0;
        async function viewGameDetails(appId, presetInfo = null) {
            const reqSeq = ++g_detailsRequestSeq;
            const modal = document.getElementById('gameModal');
            document.getElementById('modalTitle').textContent = (presetInfo && presetInfo.name) ? presetInfo.name : t('detailsLoading');
            document.getElementById('modalAppId').textContent = `AppID: ${appId}`;
            document.getElementById('btnSteamDb').href = `https://steamdb.info/app/${appId}/`;
            document.getElementById('btnSteamStore').href = `https://store.steampowered.com/app/${appId}/`;
            document.getElementById('modalDesc').textContent = '';
            document.getElementById('modalDlcCount').textContent = '...';
            document.getElementById('modalDlcList').innerHTML = '<div class="skeleton-row" style="width:100%;height:32px;"></div>';
            const modalBtnSpan = document.querySelector('#modalUnlockBtn span[data-i18n="btnUnlock"]');
            if (modalBtnSpan) {
                modalBtnSpan.textContent = presetInfo ? (g_currentLang === 'zh' ? '重新生成解锁脚本' : 'Regenerate Script') : t('btnUnlock');
            }

            const cover = document.getElementById('modalCover');
            cover.style.display = 'block';
            const keyBadge = document.getElementById('modalKeyBadge');
            keyBadge.style.display = 'none';
            const nearbyItem = g_lastSearchResults.find(x => Number(x.appId) === Number(appId));
            const initialCoverCandidates = [];
            if (presetInfo && presetInfo.headerImage) initialCoverCandidates.push(presetInfo.headerImage);
            if (nearbyItem && nearbyItem.tinyImage) initialCoverCandidates.push(nearbyItem.tinyImage);
            initialCoverCandidates.push(`https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/${appId}/header.jpg`);
            initialCoverCandidates.push(`https://cdn.cloudflare.steamstatic.com/steam/apps/${appId}/header.jpg`);
            attachImageFallback(cover, Array.from(new Set(initialCoverCandidates)), () => { cover.style.display = 'none'; });
            openModal('gameModal');
            document.getElementById('modalUnlockBtn').onclick = () => {
                closeModal();
                unlockGame(appId, encodeURIComponent(`App_${appId}`));
            };

            try {
                const res = await fetch(`/api/appdetails?appId=${appId}`);
                const data = await res.json();
                if (reqSeq !== g_detailsRequestSeq) return; // user opened another game meanwhile; discard stale data

                document.getElementById('modalTitle').textContent = data.name || `App ${appId}`;
                document.getElementById('modalDesc').textContent = data.description ||
                    (data.retired ? t('detailsRetired') : t('detailsNoDesc'));
                const ks = data.depotKeySummary || {};
                if (ks.officialDepots > 0) {
                    const m = Number(ks.matchedKeys || 0), total = Number(ks.officialDepots || 0);
                    keyBadge.style.display = 'inline-flex';
                    keyBadge.className = 'key-badge ' + (m === total ? 'has-key' : (m > 0 ? 'partial' : ''));
                    keyBadge.textContent = m > 0 ? `🔑 ${t('keyMatchedOfficial')}: ${m}/${total}` : t('keyNoKeys');
                }
                document.getElementById('modalDlcCount').textContent = (data.dlcList ? data.dlcList.length : 0);

                if (data.headerImage) {
                    const detailCandidates = [data.headerImage];
                    if (presetInfo && presetInfo.headerImage) detailCandidates.push(presetInfo.headerImage);
                    if (nearbyItem && nearbyItem.tinyImage) detailCandidates.push(nearbyItem.tinyImage);
                    detailCandidates.push(`https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/${appId}/header.jpg`);
                    cover.style.display = 'block';
                    attachImageFallback(cover, Array.from(new Set(detailCandidates)), () => { cover.style.display = 'none'; });
                }
                const modalBtnSpan2 = document.querySelector('#modalUnlockBtn span[data-i18n="btnUnlock"]');
                if (modalBtnSpan2) {
                    const installed = g_allScripts.some(s => Number(s.primaryAppId) === Number(appId));
                    modalBtnSpan2.textContent = installed ? (g_currentLang === 'zh' ? '重新生成解锁脚本' : 'Regenerate Script') : t('btnUnlock');
                }

                const dlcContainer = document.getElementById('modalDlcList');
                dlcContainer.innerHTML = '';
                if (data.dlcList && data.dlcList.length > 0) {
                    data.dlcList.forEach(dlc => {
                        const tag = document.createElement('div');
                        tag.className = 'dlc-chip';
                        const label = dlc.availableOnStore ? '' : ' · 预售/下架';
                        tag.innerHTML = `<span>${escapeHtml(dlc.name)}${label}</span> <span class="version-chip" style="font-size:10px;">${dlc.dlcId}</span>`;
                        dlcContainer.appendChild(tag);
                    });
                } else {
                    dlcContainer.innerHTML = `<div class="empty-placeholder" style="padding:6px;">${t('noDlc')}</div>`;
                }

                document.getElementById('modalUnlockBtn').onclick = () => {
                    closeModal();
                    unlockGame(appId, encodeURIComponent(data.name || `App_${appId}`));
                };
            } catch (e) {
                if (reqSeq !== g_detailsRequestSeq) return;
                document.getElementById('modalTitle').textContent = `App ${appId}`;
                document.getElementById('modalDesc').textContent = t('detailsFailed');
            }
        }

        function closeModal() {
            closeModalById('gameModal');
        }

        async function unlockGame(appId, nameEncoded) {
            const name = decodeURIComponent(nameEncoded);
            try {
                const res = await fetch('/api/unlock', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ appId: appId, gameName: name })
                });
                const data = await res.json();
                if (data.success) {
                    toast(`✨ ${t('unlockSuccess')}：${name}\nDLC: ${data.dlcCount || 0}`, 'success');
                    loadScripts();
                    const launch = await showConfirm(`${name} — ${t('unlockConfirmMsg')}`, {
                        title: t('unlockConfirmTitle'),
                        okText: t('unlockLaunchNow'),
                        cancelText: t('unlockLater')
                    });
                    if (launch) window.location.href = `steam://run/${appId}`;
                } else {
                    toast(t('unlockFail'), 'error');
                }
            } catch(e) {
                toast(t('requestError'), 'error');
            }
        }

        async function loadScripts() {
            try {
                const res = await fetch('/api/scripts');
                g_allScripts = await res.json();
                document.getElementById('scriptCount').textContent = g_allScripts.length;
                renderScripts(filteredScripts());
            } catch (e) {}
        }

        function escapeHtml(v) {
            return String(v ?? '').replace(/[&<>"']/g, c => ({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]));
        }
        function renderScripts(scripts) {
            const container = document.getElementById('scriptList');
            container.innerHTML = '';
            if (!scripts || scripts.length === 0) {
                container.innerHTML = `<div class="empty-placeholder"><div class="empty-orb">${ICONS.game}</div><span>${escapeHtml(t('emptyScripts'))}</span></div>`;
                return;
            }
            scripts.forEach((s, idx) => {
                const div = document.createElement('div');
                div.className = 'list-row';
                div.style.setProperty('--row-index', idx);
                const displayName = s.title && s.title.trim() ? s.title.trim() : (s.primaryAppId ? `App ${s.primaryAppId}` : s.fileName);
                const subText = s.primaryAppId ? `AppID ${s.primaryAppId}` : escapeHtml(s.fileName);
                const statusText = s.enabled ? t('statusActive') : t('statusDisabled');
                div.dataset.search = ((s.title || '') + ' ' + (s.fileName || '') + ' ' + (s.primaryAppId || '')).toLowerCase();
                const launchBtn = s.primaryAppId ? `
                    <button class="btn-primary btn-sm" style="width:32px;padding:6px;" title="${t('btnLaunch')}" aria-label="${t('btnLaunch')}" data-stop-click="1" onclick="window.location.href='steam://run/${s.primaryAppId}'">${ICONS.play}</button>
                ` : '';
                const cloudBtns = s.primaryAppId ? `
                    <button class="btn-secondary btn-sm" style="width:31px;padding:6px;" title="${t('btnBackup')}" aria-label="${t('btnBackup')}" data-stop-click="1" onclick="backupSaves(${s.primaryAppId}, '${encodeURIComponent(displayName).replace(/'/g, '%27')}')">${ICONS.backup}</button>
                    <button class="btn-secondary btn-sm" style="width:31px;padding:6px;" title="${t('btnRestore')}" aria-label="${t('btnRestore')}" data-stop-click="1" onclick="restoreSaves(${s.primaryAppId}, '${encodeURIComponent(displayName).replace(/'/g, '%27')}')">${ICONS.restore}</button>
                ` : '';
                div.innerHTML = `
                    <div class="row-main" ${s.primaryAppId ? 'style="cursor:pointer;"' : ''} title="${s.primaryAppId ? escapeHtml(displayName) : ''}">
                        <div class="game-art-box small">${ICONS.game}</div>
                        <div class="row-text">
                            <span class="row-title" title="${escapeHtml(s.fullPath)}">${escapeHtml(displayName)}</span>
                            <span class="row-desc">${subText}<span class="status-badge ${s.enabled ? '' : 'off'}">${statusText}</span></span>
                        </div>
                    </div>
                    <div class="btn-group">
                        ${launchBtn}
                        ${cloudBtns}
                        <button class="btn-secondary btn-sm" data-stop-click="1" onclick="toggleScript('${encodeURIComponent(s.fullPath).replace(/'/g, '%27')}', ${!s.enabled})">${s.enabled ? t('btnDisable') : t('btnEnable')}</button>
                        <button class="btn-danger btn-sm" style="width:31px;padding:6px;" title="${t('btnDelete')}" aria-label="${t('btnDelete')}" data-stop-click="1" onclick="deleteScript('${encodeURIComponent(s.fullPath).replace(/'/g, '%27')}')">${ICONS.trash}</button>
                    </div>`;

                // Cover candidates: backend-resolved hashed headerImage -> legacy header.jpg -> cloudflare mirror
                if (s.primaryAppId) {
                    const artBox = div.querySelector('.game-art-box');
                    const img = document.createElement('img');
                    img.className = 'game-art';
                    img.loading = 'lazy';
                    img.alt = '';
                    img.style.cssText = 'position:absolute;inset:0;';
                    img.onload = () => img.classList.add('loaded');
                    artBox.appendChild(img);
                    const candidates = [];
                    if (s.headerImage) candidates.push(s.headerImage);
                    candidates.push(`https://shared.akamai.steamstatic.com/store_item_assets/steam/apps/${s.primaryAppId}/header.jpg`);
                    candidates.push(`https://cdn.cloudflare.steamstatic.com/steam/apps/${s.primaryAppId}/header.jpg`);
                    attachImageFallback(img, candidates, () => { img.remove(); });

                    div.querySelector('.row-main').addEventListener('click', () => {
                        viewGameDetails(s.primaryAppId, { name: displayName, headerImage: s.headerImage || '' });
                    });
                }
                container.appendChild(div);
            });
        }
        function filteredScripts() {
            const q = document.getElementById('scriptFilterInput').value.toLowerCase().trim();
            if (!q) return g_allScripts;
            return g_allScripts.filter(s =>
                (s.title && s.title.toLowerCase().includes(q)) ||
                (s.fileName && s.fileName.toLowerCase().includes(q)) ||
                (s.primaryAppId && s.primaryAppId.toString().includes(q))
            );
        }
        let g_scriptFilterTimer = null;
        function filterScripts() {
            if (g_scriptFilterTimer) clearTimeout(g_scriptFilterTimer);
            g_scriptFilterTimer = setTimeout(() => {
                const q = document.getElementById('scriptFilterInput').value.toLowerCase().trim();
                document.querySelectorAll('#scriptList .list-row').forEach((row) => {
                    row.style.display = (!q || (row.dataset.search || '').includes(q)) ? '' : 'none';
                });
            }, 120);
        }

        let savedHasPassword = false;
        async function openCloudModal() {
            openModal('cloudModal');
            document.getElementById('cloudTestMsg').textContent = '';
            try {
                const res = await fetch('/api/cloud/config');
                const cfg = await res.json();
                document.getElementById('cloudEnabled').checked = !!cfg.enabled;
                document.getElementById('webdavUrl').value = cfg.serverUrl || '';
                document.getElementById('webdavUser').value = cfg.username || '';
                savedHasPassword = !!cfg.passwordSet;
                const passInput = document.getElementById('webdavPass');
                passInput.value = '';
                passInput.placeholder = savedHasPassword ? t('cloudPassSaved') : '••••••••';
                document.getElementById('webdavRoot').value = cfg.remoteRoot || 'OmniSteam_Saves';
            } catch(e) {}
            loadCloudStatus();
        }
        function formatBytes(n) {
            n = Number(n) || 0;
            if (n < 1024) return n + ' B';
            if (n < 1048576) return (n / 1024).toFixed(1) + ' KB';
            if (n < 1073741824) return (n / 1048576).toFixed(1) + ' MB';
            return (n / 1073741824).toFixed(2) + ' GB';
        }
        function cloudStatusColor(status) {
            if (status === 'success') return 'var(--success)';
            if (status === 'failed') return 'var(--danger)';
            return 'var(--warning)';
        }
        function cloudStatusLabel(status) {
            if (status === 'success') return t('cloudStatusSuccess');
            if (status === 'failed') return t('cloudStatusFailed');
            return t('cloudStatusProgress');
        }
        async function loadCloudStatus() {
            const box = document.getElementById('cloudStatusList');
            if (!box) return;
            try {
                const res = await fetch('/api/cloud/status');
                const list = await res.json();
                if (!Array.isArray(list) || list.length === 0) {
                    box.innerHTML = `<div class="empty-placeholder" style="padding:14px 0; font-size:12px;">${t('cloudHistoryEmpty')}</div>`;
                    return;
                }
                list.sort((a, b) => String(b.timestamp || '').localeCompare(String(a.timestamp || '')));
                box.innerHTML = '';
                list.slice(0, 20).forEach(s => {
                    const action = s.action === 'restore' ? t('cloudActionRestore') : t('cloudActionBackup');
                    const row = document.createElement('div');
                    row.style.cssText = 'display:flex; justify-content:space-between; align-items:center; gap:8px; background:rgba(255,255,255,0.03); border:1px solid var(--border); border-radius:10px; padding:8px 11px; font-size:11.5px;';
                    row.innerHTML = `
                        <span style="display:flex; gap:7px; align-items:center; overflow:hidden;">
                            <strong style="color:var(--primary);">App ${escapeHtml(s.appId)}</strong>
                            <span style="color:var(--text-muted);">${action}</span>
                            <span style="color:var(--text-sub);font-family:var(--font-mono);font-size:10.5px;">${escapeHtml(s.timestamp || '')}</span>
                        </span>
                        <span style="display:flex; gap:9px; align-items:center; flex-shrink:0;">
                            <span style="color:var(--text-sub);font-family:var(--font-mono);font-size:10.5px;">${escapeHtml(s.fileCount || 0)}f · ${formatBytes(s.totalBytes)}</span>
                            <strong style="color:${cloudStatusColor(s.status)};">${cloudStatusLabel(s.status)}</strong>
                        </span>`;
                    box.appendChild(row);
                });
            } catch(e) {
                box.innerHTML = `<div class="empty-placeholder" style="padding:14px 0; font-size:12px;">${t('cloudHistoryEmpty')}</div>`;
            }
        }
        function openDoctorModal() {
            openModal('doctorModal');
            runDoctor();
        }
        function closeDoctorModal() {
            closeModalById('doctorModal');
        }
        function doctorLevelMeta(level) {
            if (level === 'pass') return { label: t('doctorPass'), color: 'var(--success)', icon: '✓' };
            if (level === 'warning') return { label: t('doctorWarn'), color: 'var(--warning)', icon: '!' };
            if (level === 'error') return { label: t('doctorError'), color: 'var(--danger)', icon: '✕' };
            return { label: t('doctorInfo'), color: 'var(--text-muted)', icon: 'i' };
        }
        async function runDoctor() {
            const summary = document.getElementById('doctorSummary');
            const list = document.getElementById('doctorList');
            const btn = document.getElementById('btnRerunDoctor');
            btn.disabled = true;
            summary.innerHTML = `<span style="color:var(--text-muted);">${t('doctorRunning')}</span>`;
            list.innerHTML = '<div class="skeleton-row"></div><div class="skeleton-row"></div><div class="skeleton-row"></div>';
            try {
                const res = await fetch('/api/doctor');
                const report = await res.json();
                const healthy = !!report.overallHealthy;
                summary.innerHTML = `
                    <span class="status-pill" style="border-color:${healthy ? 'rgba(52,211,153,0.3)' : 'rgba(251,191,36,0.3)'}; color:${healthy ? 'var(--success)' : 'var(--warning)'};">
                        <span class="dot ${healthy ? 'online' : 'warning'}"></span><strong>${healthy ? t('doctorHealthy') : t('doctorAttention')}</strong>
                    </span>
                    <span style="color:var(--text-sub); font-size:12px;">${escapeHtml(report.passCount || 0)} ${t('doctorPass')} · ${escapeHtml(report.warningCount || 0)} ${t('doctorWarn')} · ${escapeHtml(report.errorCount || 0)} ${t('doctorError')}</span>`;
                list.innerHTML = '';
                let lastCat = '';
                (report.items || []).forEach(item => {
                    if (item.category !== lastCat) {
                        lastCat = item.category;
                        const cat = document.createElement('div');
                        cat.style.cssText = 'font-size:10.5px; font-weight:700; color:var(--text-sub); text-transform:uppercase; letter-spacing:0.8px; margin-top:6px;';
                        cat.textContent = item.category;
                        list.appendChild(cat);
                    }
                    const meta = doctorLevelMeta(item.level);
                    const row = document.createElement('div');
                    row.style.cssText = 'background:rgba(255,255,255,0.035); border:1px solid var(--border); border-left:3px solid ' + meta.color + '; border-radius:11px; padding:10px 13px;';
                    let html = `<div style="display:flex; justify-content:space-between; gap:8px; align-items:center;">
                            <strong style="font-size:12.5px;">${escapeHtml(item.name)}</strong>
                            <span style="font-size:11px; color:${meta.color}; flex-shrink:0; font-weight:600;">${meta.label}</span>
                        </div>
                        <div style="font-size:11.5px; color:var(--text-muted); margin-top:4px; line-height:1.5;">${escapeHtml(item.message)}</div>`;
                    if (item.recommendation) {
                        html += `<div style="font-size:11px; color:var(--primary); margin-top:5px;">💡 ${escapeHtml(item.recommendation)}</div>`;
                    }
                    row.innerHTML = html;
                    list.appendChild(row);
                });
            } catch(e) {
                summary.innerHTML = `<span style="color:var(--danger);">❌ ${escapeHtml(String(e))}</span>`;
            } finally {
                btn.disabled = false;
            }
        }
        function closeCloudModal() {
            closeModalById('cloudModal');
        }
        async function testCloudConnection() {
            const msg = document.getElementById('cloudTestMsg');
            const btn = document.getElementById('btnTestCloud');
            const label = btn.querySelector('span') || btn;
            label.textContent = t('doctorRunning');
            btn.disabled = true;
            msg.style.color = 'var(--text-muted)';
            msg.textContent = t('cloudTesting');
            try {
                const res = await fetch('/api/cloud/test', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({
                        serverUrl: document.getElementById('webdavUrl').value.trim(),
                        username: document.getElementById('webdavUser').value.trim(),
                        password: document.getElementById('webdavPass').value.trim(),
                        remoteRoot: document.getElementById('webdavRoot').value.trim()
                    })
                });
                const data = await res.json();
                if (data.success) {
                    msg.style.color = 'var(--success)';
                    msg.textContent = t('cloudTestOk');
                } else {
                    msg.style.color = 'var(--danger)';
                    msg.textContent = t('cloudTestFail') + ': ' + (data.message || '');
                }
            } catch(e) {
                msg.style.color = 'var(--danger)';
                msg.textContent = t('requestError');
            } finally {
                label.textContent = t('btnTest');
                btn.disabled = false;
            }
        }
        async function saveCloudConfig() {
            const pass = document.getElementById('webdavPass').value.trim();
            try {
                const res = await fetch('/api/cloud/config', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({
                        enabled: document.getElementById('cloudEnabled').checked,
                        serverUrl: document.getElementById('webdavUrl').value.trim(),
                        username: document.getElementById('webdavUser').value.trim(),
                        password: pass || (savedHasPassword ? '__OMNI_KEEP__' : ''),
                        remoteRoot: document.getElementById('webdavRoot').value.trim()
                    })
                });
                const data = await res.json();
                if (data.success) {
                    toast(t('cloudSaveOk'), 'success');
                    closeCloudModal();
                } else {
                    toast(t('cloudSaveFail'), 'error');
                }
            } catch(e) {
                toast(t('requestError'), 'error');
            }
        }
        async function backupSaves(appId, nameEncoded) {
            const name = decodeURIComponent(nameEncoded);
            try {
                const res = await fetch('/api/cloud/backup', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ appId: appId })
                });
                const data = await res.json();
                if (data.success) toast(`${name}: ${t('backupOk')}`, 'success');
                else toast(`${t('backupFail')}: ${data.message || t('backupHint')}`, 'error', 6000);
            } catch(e) {
                toast(t('requestError'), 'error');
            }
            loadCloudStatus();
        }
        async function restoreSaves(appId, nameEncoded) {
            const name = decodeURIComponent(nameEncoded);
            if (!(await showConfirm(`${name}\n${t('restoreConfirm')}`, { title: t('restoreTitle'), danger: true }))) return;
            try {
                const res = await fetch('/api/cloud/restore', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ appId: appId })
                });
                const data = await res.json();
                if (data.success) toast(`${name}: ${t('restoreOk')}`, 'success');
                else toast(`${t('restoreFail')}: ${data.message || t('restoreNoBackup')}`, 'error');
            } catch(e) {
                toast(t('requestError'), 'error');
            }
            loadCloudStatus();
        }

        async function toggleScript(pathEncoded, enable) {
            const path = decodeURIComponent(pathEncoded);
            try {
                await fetch('/api/toggle', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ filePath: path, enable: enable })
                });
            } catch(e) {}
            loadScripts();
        }

        async function deleteScript(pathEncoded) {
            if (!(await showConfirm(t('deleteConfirm'), { title: t('deleteConfirmTitle'), danger: true }))) return;
            const path = decodeURIComponent(pathEncoded);
            try {
                await fetch('/api/delete', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ filePath: path })
                });
            } catch(e) {}
            loadScripts();
        }

        async function openSettingsModal() {
            openModal('settingsModal');
            document.getElementById('settingsMsg').textContent = '';
            try {
                const [autoRes, cloudRes] = await Promise.all([fetch('/api/autostart'), fetch('/api/cloud/config')]);
                const auto = await autoRes.json();
                const cloud = await cloudRes.json();
                document.getElementById('autostartEnabled').checked = !!auto.enabled;
                document.getElementById('settingsCloudEnabled').checked = !!cloud.enabled;
            } catch(e) {}
        }
        function closeSettingsModal() {
            closeModalById('settingsModal');
        }
        function settingsFeedback(ok) {
            const msg = document.getElementById('settingsMsg');
            msg.style.color = ok ? 'var(--success)' : 'var(--danger)';
            msg.textContent = ok ? t('settingsSaved') : t('settingsFailed');
        }
        async function toggleAutostart(box) {
            try {
                const res = await fetch('/api/autostart', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ enabled: box.checked })
                });
                const data = await res.json();
                box.checked = !!data.enabled; // reflect the real OS state
                settingsFeedback(!!data.success);
            } catch(e) {
                box.checked = !box.checked;
                settingsFeedback(false);
            }
        }
        async function toggleCloudSync(box) {
            try {
                const res = await fetch('/api/cloud/config', {
                    method: 'POST',
                    headers: {'Content-Type': 'application/json'},
                    body: JSON.stringify({ enabled: box.checked })
                });
                const data = await res.json();
                settingsFeedback(!!data.success);
                if (!data.success) box.checked = !box.checked;
            } catch(e) {
                box.checked = !box.checked;
                settingsFeedback(false);
            }
        }

        // Pointer-tracking specular highlight for glass surfaces
        let initSpecularLastTarget = null;
        (function initSpecular() {
            let raf = null;
            document.addEventListener('pointermove', (e) => {
                if (raf) return;
                raf = requestAnimationFrame(() => {
                    raf = null;
                    const rawTarget = e.target instanceof Element ? e.target.closest('.glass') : null;
                    // Only highlight compact chrome surfaces; setting inherited --mx/--my on the
                    // workspace panels invalidates style for every row on every mouse-move frame.
                    if (!rawTarget || rawTarget.querySelector('.list-row, .script-list, #scriptList, #searchResults')) {
                        if (initSpecularLastTarget) {
                            initSpecularLastTarget.style.removeProperty('--mx');
                            initSpecularLastTarget.style.removeProperty('--my');
                            initSpecularLastTarget = null;
                        }
                        return;
                    }
                    if (initSpecularLastTarget && initSpecularLastTarget !== rawTarget) {
                        initSpecularLastTarget.style.removeProperty('--mx');
                        initSpecularLastTarget.style.removeProperty('--my');
                    }
                    initSpecularLastTarget = rawTarget;
                    const target = rawTarget;
                    const rect = target.getBoundingClientRect();
                    target.style.setProperty('--mx', ((e.clientX - rect.left) / rect.width * 100).toFixed(1) + '%');
                    target.style.setProperty('--my', ((e.clientY - rect.top) / rect.height * 100).toFixed(1) + '%');
                });
            }, { passive: true });
        })();

        function enhanceGlassSelects() {
            const chevron = '<svg class="gs-chevron" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.2" stroke-linecap="round" stroke-linejoin="round"><path d="m6 9 6 6 6-6"/></svg>';
            const checkIcon = '<svg class="gs-check" viewBox="0 0 24 24" fill="none" stroke="currentColor" stroke-width="2.6" stroke-linecap="round" stroke-linejoin="round"><path d="M20 6 9 17l-5-5"/></svg>';
            document.querySelectorAll('select').forEach(sel => {
                if (sel.dataset.glassified) return;
                sel.dataset.glassified = '1';
                sel.classList.add('native-select-proxy');
                sel.tabIndex = -1;

                const wrap = document.createElement('div');
                wrap.className = 'glass-select';
                wrap.style.width = sel.id === 'regionSelect' ? '148px' : '176px';
                sel.parentNode.insertBefore(wrap, sel);
                wrap.appendChild(sel);

                const trigger = document.createElement('button');
                trigger.type = 'button';
                trigger.className = 'gs-trigger';
                trigger.id = sel.id + 'GlassBtn';
                trigger.setAttribute('aria-haspopup', 'listbox');
                trigger.setAttribute('aria-expanded', 'false');
                trigger.innerHTML = `<span class="gs-label"></span>${chevron}`;
                wrap.appendChild(trigger);

                const menu = document.createElement('div');
                menu.className = 'gs-menu';
                menu.setAttribute('role', 'listbox');
                document.body.appendChild(menu);

                let focusIdx = -1;
                const positionMenu = () => {
                    const r = trigger.getBoundingClientRect();
                    menu.style.left = Math.max(8, Math.min(r.left, window.innerWidth - menu.offsetWidth - 8)) + 'px';
                    const belowSpace = window.innerHeight - r.bottom;
                    menu.style.top = (belowSpace < menu.offsetHeight + 16 && r.top > menu.offsetHeight + 12)
                        ? (r.top - menu.offsetHeight - 7) + 'px'
                        : (r.bottom + 7) + 'px';
                    menu.style.minWidth = r.width + 'px';
                };
                const sync = () => {
                    const opt = sel.options[sel.selectedIndex];
                    trigger.querySelector('.gs-label').textContent = opt ? opt.textContent : '';
                    trigger.disabled = sel.disabled;
                    menu.querySelectorAll('.gs-option').forEach((b, i) => {
                        b.classList.toggle('selected', i === sel.selectedIndex);
                        b.setAttribute('aria-selected', i === sel.selectedIndex ? 'true' : 'false');
                    });
                };
                const renderOptions = () => {
                    menu.innerHTML = '';
                    Array.from(sel.options).forEach((opt, idx) => {
                        const b = document.createElement('button');
                        b.type = 'button';
                        b.className = 'gs-option';
                        b.setAttribute('role', 'option');
                        b.innerHTML = `<span>${escapeHtml(opt.textContent)}</span>${checkIcon}`;
                        b.addEventListener('click', (e) => {
                            e.stopPropagation();
                            sel.selectedIndex = idx;
                            sync();
                            sel.dispatchEvent(new Event('change', { bubbles: true }));
                            close();
                            trigger.focus();
                        });
                        menu.appendChild(b);
                    });
                    sync();
                };
                const highlightFocus = () => {
                    menu.querySelectorAll('.gs-option').forEach((b, i) => b.classList.toggle('focused', i === focusIdx));
                };
                const open = () => {
                    document.querySelectorAll('.gs-menu.open').forEach(m => { if (m !== menu) m.classList.remove('open'); });
                    document.querySelectorAll('.gs-trigger.open').forEach(t => { if (t !== trigger) { t.classList.remove('open'); t.setAttribute('aria-expanded', 'false'); } });
                    menu.classList.add('open');
                    trigger.classList.add('open');
                    trigger.setAttribute('aria-expanded', 'true');
                    positionMenu();
                    focusIdx = sel.selectedIndex;
                    highlightFocus();
                };
                const close = () => {
                    menu.classList.remove('open');
                    trigger.classList.remove('open');
                    trigger.setAttribute('aria-expanded', 'false');
                    focusIdx = -1;
                    highlightFocus();
                };
                trigger.addEventListener('click', (e) => {
                    e.stopPropagation();
                    menu.classList.contains('open') ? close() : open();
                });
                window.addEventListener('resize', () => { if (menu.classList.contains('open')) positionMenu(); });
                window.addEventListener('scroll', () => { if (menu.classList.contains('open')) positionMenu(); }, true);
                trigger.addEventListener('keydown', (e) => {
                    const isOpen = menu.classList.contains('open');
                    if (e.key === 'ArrowDown' || e.key === 'ArrowUp') {
                        e.preventDefault();
                        if (!isOpen) { open(); return; }
                        focusIdx = (focusIdx + (e.key === 'ArrowDown' ? 1 : -1) + sel.options.length) % sel.options.length;
                        highlightFocus();
                    } else if (e.key === 'Enter' && isOpen) {
                        e.preventDefault();
                        if (focusIdx >= 0) menu.querySelectorAll('.gs-option')[focusIdx].click();
                    } else if (e.key === 'Escape' && isOpen) {
                        e.stopPropagation();
                        close();
                    }
                });
                document.addEventListener('click', (e) => { if (!wrap.contains(e.target)) close(); });
                sel.addEventListener('change', sync);
                renderOptions();
            });
        }

        applyLanguage();
        enhanceGlassSelects();
        loadScripts();
        fetchStatus();
        setInterval(fetchStatus, 3000);
    </script>
</body>
</html>)rawhtml";
} // namespace

std::string StaticAssets::GetIndexHtml() {
    std::string html = kRawIndexHtml;
    size_t pos = html.find("{{VERSION}}");
    if (pos != std::string::npos) {
        html.replace(pos, 11, OMNISTEAM_VERSION);
    }
    return html;
}

} // namespace Manager
