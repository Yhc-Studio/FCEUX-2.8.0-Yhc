int32 NeoFilterSound(int32 *in, int32 *out, uint32 inlen, int32 *leftover);
int32 NeoFilterSoundStereo(int32 *in, int32 *deltaLIn, int32 *deltaRIn,
	int32 *out, int32 *deltaLOut, int32 *deltaROut, uint32 inlen, int32 *leftover);
void SexyFilterStereoDelta(int32 *in, int32 *out, int32 count, int side);
void SexyFilter2StereoDelta(int32 *in, int32 count, int side);
void ResetStereoFilterState(void);
void MakeFilters(int32 rate);
void SexyFilter(int32 *in, int32 *out, int32 count);
