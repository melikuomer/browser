# Speedometer 3.1 on the phone: browser m9 vs Chrome (2026-10-20)

Owner's run of browser-m9.apk on the same phone (Samsung SM-S721B); screenshots phone-m9-score.jpg, phone-m9-details.jpg. Score **8.151 ± 0.066** vs Chrome **24.91** (32.7 %). Geomean 122.70 ms vs 41.63 ms (2.95x). Values read from the screenshot (means of the run).

| workload | ours ms | Chrome ms | ours / Chrome |
|---|---:|---:|---:|
| TodoMVC-Lit-Complex-DOM | 112.47 | 18.37 | 6.12x |
| TodoMVC-React-Redux | 226.86 | 41.07 | 5.52x |
| TodoMVC-React-Complex-DOM | 184.98 | 38.16 | 4.85x |
| Editor-CodeMirror | 103.03 | 26.97 | 3.82x |
| TodoMVC-jQuery | 471.47 | 125.41 | 3.76x |
| Perf-Dashboard | 203.03 | 56.83 | 3.57x |
| TodoMVC-Vue | 75.99 | 24.80 | 3.06x |
| TodoMVC-WebComponents | 68.43 | 22.78 | 3.00x |
| Charts-chartjs | 167.59 | 58.92 | 2.84x |
| TodoMVC-JavaScript-ES6-Webpack-Complex-DOM | 107.06 | 40.69 | 2.63x |
| React-Stockcharts-SVG | 249.89 | 96.16 | 2.60x |
| NewsSite-Nuxt | 240.40 | 92.51 | 2.60x |
| TodoMVC-Angular-Complex-DOM | 90.43 | 35.36 | 2.56x |
| NewsSite-Next | 201.00 | 82.78 | 2.43x |
| Charts-observable-plot | 143.31 | 61.08 | 2.35x |
| TodoMVC-Backbone | 69.30 | 30.08 | 2.30x |
| TodoMVC-Preact-Complex-DOM | 33.46 | 14.82 | 2.26x |
| TodoMVC-Svelte-Complex-DOM | 26.85 | 12.77 | 2.10x |
| TodoMVC-JavaScript-ES5 | 101.54 | 49.16 | 2.07x |
| Editor-TipTap | 143.34 | 85.84 | 1.67x |

Caveats: canvas and SVG accept drawing calls but draw nothing, so the Charts and Stockcharts times leave out real drawing; one run.
