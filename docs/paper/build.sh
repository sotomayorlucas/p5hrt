#!/usr/bin/env bash
# Regenera los PDFs de la documentacion. Requiere pdflatex (texlive).
set -e
cd "$(dirname "$0")"
for doc in p5hrt-paper p5hrt-manual p5hrt-guia-completa; do
    pdflatex -interaction=nonstopmode "$doc.tex" >/dev/null 2>&1
    pdflatex -interaction=nonstopmode "$doc.tex" >/dev/null 2>&1
    echo "$doc.pdf: $(pdfinfo "$doc.pdf" 2>/dev/null | awk '/Pages/{print $2}') paginas"
done
rm -f ./*.aux ./*.log ./*.out
