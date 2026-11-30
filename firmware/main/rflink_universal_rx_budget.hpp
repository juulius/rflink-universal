#pragma once
// Startup-only preference: full retained evidence before optional metadata.
// A failed attempt must release all resources it acquired.
namespace rflink::universal {
template<class Attempt>
bool configure_preferred_details(Attempt attempt) {
  return attempt(100,true) || attempt(100,false) ||
         attempt(50,true) || attempt(50,false);
}
} // namespace rflink::universal
