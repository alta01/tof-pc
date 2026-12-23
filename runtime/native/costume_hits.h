/* Rue's own hitboxes, worn by hatless Rue in Costume B (costume.c, ModelSwap.hits in models.h).
 *
 * PLACEHOLDER: not baked yet, so the row carries no hitboxes and Costume B still hits with the hatless model's own
 * events. To bake (needs the disc), run a Costume A fight with TOF_MODEL_BAKE=0 and turn its log into
 * this file:
 *   py -3.14 -m tools.model.hitbake LOG... --name rue -o native/costume_hits.h
 * The tool writes RUE_HITS as a table of ModelHit rows and RUE_NHITS as its length. */
#ifndef TOF_COSTUME_HITS_H
#define TOF_COSTUME_HITS_H

#define RUE_HITS 0
#define RUE_NHITS 0u

#endif
