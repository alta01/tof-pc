"""Tools for the on-disc character model format (tof.formats.character).

  py -3.14 -m tools.model.find_verts RIP_LOG     find the disc files that hold a rip's model-space vertices
  py -3.14 -m tools.model.census                 parse every bundle and test the rest pose
  py -3.14 -m tools.model.riptest RIP_LOG BUNDLE compare a bundle with a runtime capture
  py -3.14 -m tools.model.preview BUNDLE OUT.png render the rest pose
  py -3.14 -m tools.model.hitbake LOG... --name rue -o native/costume_hits.h
                                                 a model swap's hitbox table from TOF_MODEL_BAKE logs
"""
