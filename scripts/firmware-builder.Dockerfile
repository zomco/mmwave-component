FROM ghcr.io/esphome/esphome:2026.9.1
ENV PLATFORMIO_GLOBALLIB_DIR=
COPY scripts/apply_esphome_patch.py /opt/mmwave/scripts/apply_esphome_patch.py
COPY patches/ /opt/mmwave/patches/
RUN python -c "from pathlib import Path; [p.write_bytes(p.read_bytes().replace(b'\r\n', b'\n')) for p in Path('/opt/mmwave/patches').glob('*.patch')]"
RUN python /opt/mmwave/scripts/apply_esphome_patch.py --esphome-package "$(python -c 'import esphome, pathlib; print(pathlib.Path(esphome.__file__).parent)')"
COPY .esphome-build-action/entrypoint.py /entrypoint.py
COPY scripts/release_build_entry.py /opt/mmwave/scripts/release_build_entry.py
ENTRYPOINT ["python", "/opt/mmwave/scripts/release_build_entry.py"]
