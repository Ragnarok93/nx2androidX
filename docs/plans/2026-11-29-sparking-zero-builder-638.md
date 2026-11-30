# Sparking ZERO — builder 638 follow-up

- Builder 638: c9edf41a3d6a2bd9f128156604dd4c769f1b7a5b (Phase III branch).
- The supplied export contains historical attempts: the update attempt did not recognize v327680, whereas builder 638 registers it.
- The registered v0 split reported 13,769 shaders, 1,215 compute facts and 3,281 pairs, but failed bytewise map comparison. Exact key equality is not established by counts.
- For v0 only, reconcile the donor map against the generated key/stage inventory and exact fact/pair data in a private profile. Reject malformed maps and any changed key, stage, fact or pair. Never edit donor evidence. Translate using the newly generated package layout.
- A DLC NCA out-of-range header read now receives a contextual fatal diagnostic. No corrupt or omitted DLC is silently accepted.
- Pending: full CI, real v0 map reconciliation, 2.0.76 extraction without the offending DLC or with a verified replacement, shader translation and Android gameplay. No device success claimed.
